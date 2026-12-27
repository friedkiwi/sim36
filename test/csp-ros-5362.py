#!/usr/bin/env python3
"""The 5362 IPL ROS on the microcode CSP, instruction for instruction
against a reference trace from the research emulator.

SIM/36 runs with `csp_type microcode`, model 5362, the real MSP attached and
no disk or other attachment, from power-on to the CSP's first stop, with
`trace csp` on: the monitor's ordinary commands (`ipl pause`, `step`), one
trace line per CSP instruction (src/Processors/Microcode/CspTrace.h).  The
trace must equal the reference line for line.

Environment:
    SIM36                  the sim36 executable (default build/linux/sim36)
    SIM36_FIRMWARE_5362    the 5362 ROS file, 8264791.bin; else the file is
                           looked for under SIM36_FIRMWARE_MEDIA
    SIM36_CSP_XCHECK_REF   the reference trace (made outside the repository
                           by the research emulator's cross-check tool, see
                           docs/hardware-csp.md "Running the cross-check")
    SIM36_CSP_TRACE_KEEP   if set, a folder to keep SIM/36's trace in

Without the ROS or the reference the gate is skipped (77).  Both are
derived from IBM's ROS: never part of the repository.
"""
import collections
import os
import re
import shutil
import subprocess
import sys
import tempfile

SKIP = 77
CONTEXT = 20
# More than the ROS needs to reach its stop with no attachments; a run
# that does not stop by then is a failure, not a hang.
RUN_LIMIT = 50000000
FIELDS = ('count', 'level', 'address', 'word', 'word2', 'src')
# A CSP instruction line in the monitor's output: the tracer's "csp" tag,
# then the record.  Other output, and other csp-class lines, do not match.
RECORD = re.compile(r'^csp +(\d{10} [0-5M] [0-9a-f]{4} [0-9a-f]{4} [0-9a-f]{4} [0-9a-f]{4})$')


def isolated(cmd):
    """The command, run where the station listeners (2301 and up while the
    multiplexer is off) cannot meet another process's ports.  Under ctest
    (test/netns-exec.py, which sets SIM36_TEST_PORTS_ISOLATED) the gate is
    isolated already; run by hand it goes through netns-exec.py itself: a
    private network namespace, else the shared port lock."""
    if os.environ.get('SIM36_TEST_PORTS_ISOLATED'):
        return cmd
    return [sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'netns-exec.py')] + cmd


def find_ros():
    path = os.environ.get('SIM36_FIRMWARE_5362', '')
    if path:
        return path if os.path.isfile(path) else None
    media = os.environ.get('SIM36_FIRMWARE_MEDIA', '')
    if media and os.path.isdir(media):
        for root, _dirs, files in os.walk(media, followlinks=True):
            if '8264791.bin' in files:
                return os.path.join(root, '8264791.bin')
    return None


def records(path):
    with open(path) as f:
        for line in f:
            line = line.rstrip('\r\n')
            if line and not line.startswith('#'):
                yield line


def compare(ref, sim, card=False):
    """0 when identical; else print the first difference and return 1.

    With the panel card the CSP starts with the registers the card's own
    self test left (docs/hardware-csp.md section 18.10), where the reference
    started from zeros.  The only one a trace line shows is the SRC (LSR
    0B): until the ROS first writes it, the SRC field is not compared."""
    before = collections.deque(maxlen=CONTEXT)
    a, b = records(ref), records(sim)
    n = 0
    leftover = None
    while True:
        la, lb = next(a, None), next(b, None)
        if la is None and lb is None:
            print('csp-ros-5362: %d instructions agree with the reference' % n)
            return 0
        if card and la is not None and lb is not None:
            fa, fb = la.split(), lb.split()
            if n == 0:
                leftover = fb[-1]
            if leftover is not None and fb[-1] == leftover and fa[:-1] == fb[:-1]:
                n += 1
                before.append(la)
                continue
            leftover = None
        if la is not None and la == lb:
            n += 1
            before.append(la)
            continue
        break
    print('FAIL: first difference after %d matching instructions' % n)
    if la is None or lb is None:
        print('%s ends here; the other goes on with: %s' % ('the reference' if la is None else 'SIM/36',
                                                            lb if la is None else la))
    else:
        fa, fb = la.split(), lb.split()
        print('differing field(s): ' + ', '.join(
            FIELDS[i] if i < len(FIELDS) else 'field %d' % (i + 1)
            for i in range(max(len(fa), len(fb)))
            if (fa[i] if i < len(fa) else None) != (fb[i] if i < len(fb) else None)))
    print('--- context (both)')
    for line in before:
        print('    ' + line)
    print('>>> reference: %s' % (la if la is not None else '(end)'))
    print('>>> SIM/36:    %s' % (lb if lb is not None else '(end)'))
    return 1


def panel_line():
    """The panel card is used only when SIM36_FIRMWARE_5362_PANEL names its
    program (2462239.bin); otherwise it is left out explicitly, so files in
    the current folder never change the run."""
    panel = os.environ.get('SIM36_FIRMWARE_5362_PANEL', '')
    if panel:
        print('the panel card runs its program %s' % panel)
        return 'set firmware 5362-panel "%s"\n' % os.path.abspath(panel)
    return 'set firmware 5362-panel none\n'


def main():
    ros = find_ros()
    if ros is None:
        print('SKIP: set SIM36_FIRMWARE_5362 to the 5362 IPL ROS (8264791.bin), see docs/firmware.md')
        return SKIP
    ref = os.environ.get('SIM36_CSP_XCHECK_REF', '')
    if not ref or not os.path.isfile(ref):
        print('SKIP: set SIM36_CSP_XCHECK_REF to a reference trace, see docs/hardware-csp.md')
        return SKIP
    sim36 = os.path.abspath(os.environ.get('SIM36', 'build/linux/sim36'))
    if not os.access(sim36, os.X_OK):
        print('SKIP: no sim36 executable at %s (set SIM36)' % sim36)
        return SKIP

    tmp = tempfile.mkdtemp(prefix='sim36-csp-ros-')
    try:
        output = os.path.join(tmp, 'sim36.out')
        trace = os.path.join(tmp, 'sim36.trace')
        script = os.path.join(tmp, 'run.sim')
        # The machine definition needs a volume.  The reference was made
        # with an empty channel, so the run keeps it empty: no attachment
        # sees the blank disk.
        disk = os.path.join(tmp, 'blank.img')
        with open(script, 'w') as f:
            f.write('set terminal multiplex off\n'
                    'set machine model 5362\n'
                    'set machine csp-type microcode\n'
                    'set machine csp-attachments none\n'
                    'create disk0 "%s" 20M\n'
                    'set firmware 5362 "%s"\n'
                '%s'
                    'trace csp\n'
                    'ipl pause\n'
                    'step %d\n'
                    'trace off\n'
                    'show csp\n'
                    'quit\n' % (disk, os.path.abspath(ros), panel_line(), RUN_LIMIT))
        # About 2.5 million trace lines: to a file, not into memory.
        with open(output, 'w') as out:
            p = subprocess.run(isolated([sim36, '-s', script]), cwd=tmp, stdin=subprocess.DEVNULL,
                               stdout=out, stderr=subprocess.STDOUT, timeout=1500)
        lines = 0
        other = []
        with open(output) as f, open(trace, 'w') as t:
            for line in f:
                m = RECORD.match(line.rstrip('\r\n'))
                if m:
                    t.write(m.group(1) + '\n')
                    lines += 1
                else:
                    other.append(line)
        sys.stdout.write(''.join(other))
        if p.returncode != 0:
            print('FAIL: sim36 exited %d' % p.returncode)
            return 1
        if lines == 0:
            print('FAIL: no CSP trace lines in the output')
            return 1
        if 'stopped:' not in ''.join(other):
            print('FAIL: the CSP did not stop within %d instructions' % RUN_LIMIT)
        rc = compare(ref, trace, bool(os.environ.get('SIM36_FIRMWARE_5362_PANEL', '')))
        keep = os.environ.get('SIM36_CSP_TRACE_KEEP', '')
        if keep:
            os.makedirs(keep, exist_ok=True)
            shutil.copy(trace, os.path.join(keep, 'sim36-5362.trace'))
        return rc
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
