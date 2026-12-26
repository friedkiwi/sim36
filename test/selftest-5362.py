#!/usr/bin/env python3
"""IBM's 5362 customer setup diskette on the microcode CSP.

Two runs from power-on, on a 5362 with a blank 30 MB fixed disk and the
customer setup diskette (DSKT01) in the drive:

1. IPL option 0000: the diskette runs the fixed-disk problem determination.
   It must end in a processor wait with SRC 194F on the panel, the
   "no failure found" result for a one-drive machine.
2. IPL option 1000: the customer setup checkout.  After it, the console must
   show the Configure-Customize program's first menu: the CSP still
   running with no stop, the work station controller's code running on its
   own processor, and a full screen with the cursor on the option field.

The checks look at machine state only (SRC, stop, cursor, how many rows
the screen fills); no IBM screen text is part of the repository.

Environment:
    SIM36                the sim36 executable (default build/linux/sim36)
    SIM36_FIRMWARE_5362  the 5362 ROS file, 8264791.bin; else the file is
                         looked for under SIM36_FIRMWARE_MEDIA
    SIM36_DSKT01         the customer setup diskette as an ImageDisk capture
                         (S36_130_DKST01_1.IMD, release 5.10)
    SIM36_SELFTEST_KEEP  if set, a folder to keep the monitor output in

Without the ROS or the diskette the gate is skipped (77).  Both are IBM's:
never part of the repository.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

SKIP = 77
# The problem determination stops by itself; the setup runs on forever at
# its menu, so it is run a fixed number of CSP instructions past the point
# where the menu appears.
DETERMINATION_LIMIT = 600000000
SETUP_INSTRUCTIONS = 480000000
CSP_LINE = re.compile(r'^CSP: (\d+) instructions, level \S+, SRC ([0-9A-F]{4}), (.*)$')
CSP_I_LINE = re.compile(r'^CSP/I C0: (\d+) instructions')
STATION_LINE = re.compile(r'cursor (\d+),(\d+)')
ROW_LINE = re.compile(r'^ ?(\d+) \|(.*)\|$')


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


def run(sim, work, name, ros, diskette, option, instructions):
    disk = os.path.join(work, name + '-disk.img')
    script = os.path.join(work, name + '.sim')
    with open(script, 'w') as f:
        f.write('set terminal multiplex off\n'
                'set machine model 5362\n'
                'set machine csp-type microcode\n'
                'set machine ipl-source diskette\n'
                'set machine ipl-option %s\n'
                'set firmware 5362 "%s"\n'
                'create disk0 "%s" 30M --yes\n'
                'attach diskette0 "%s"\n'
                'ipl pause\n'
                'step %d\n'
                'show csp\n'
                'console screen\n'
                'quit\n' % (option, ros, disk, diskette, instructions))
    # Each run in its own network namespace where available, so the
    # station listeners never meet another test's.
    cmd = [sim, '-s', script]
    if shutil.which('unshare') and subprocess.run(['unshare', '-rn', 'true'],
                                                   capture_output=True).returncode == 0:
        cmd = ['unshare', '-rn', 'sh', '-c', 'ip link set lo up 2>/dev/null; exec "$0" "$@"'] + cmd
    out = subprocess.run(cmd, cwd=work, capture_output=True, text=True, timeout=3000)
    text = out.stdout + out.stderr
    keep = os.environ.get('SIM36_SELFTEST_KEEP', '')
    if keep:
        os.makedirs(keep, exist_ok=True)
        with open(os.path.join(keep, name + '.out'), 'w') as f:
            f.write(text)
    return text


def last_csp(text):
    found = None
    for line in text.splitlines():
        m = CSP_LINE.match(line)
        if m:
            found = (int(m.group(1)), m.group(2), m.group(3))
    return found


def main():
    sim = os.environ.get('SIM36', os.path.join('build', 'linux', 'sim36'))
    ros = find_ros()
    diskette = os.environ.get('SIM36_DSKT01', '')
    if ros is None or not diskette or not os.path.isfile(diskette):
        print('skipped: set SIM36_FIRMWARE_5362 (or SIM36_FIRMWARE_MEDIA) and SIM36_DSKT01 '
              '(docs/hardware-csp.md, "Verifying the self-test diskettes")')
        return SKIP
    failures = 0
    work = tempfile.mkdtemp(prefix='sim36-selftest-')
    try:
        text = run(sim, work, 'determination', ros, diskette, '0000', DETERMINATION_LIMIT)
        csp = last_csp(text)
        if csp is None or csp[1] != '194F' or 'processor wait' not in csp[2]:
            print('FAIL: option 0000 should end in a processor wait with SRC 194F; got %s' % (csp,))
            failures += 1
        else:
            print('selftest-5362: option 0000 ends with SRC 194F after %d CSP instructions' % csp[0])

        text = run(sim, work, 'setup', ros, diskette, '1000', SETUP_INSTRUCTIONS)
        csp = last_csp(text)
        if csp is None or csp[2] != 'running':
            print('FAIL: option 1000: the CSP should still be running; got %s' % (csp,))
            failures += 1
        cspi = [int(m.group(1)) for m in map(CSP_I_LINE.match, text.splitlines()) if m]
        if not cspi or cspi[-1] < 1000000:
            print('FAIL: option 1000: the work station controller code should be running on the CSP/I; '
                  'it ran %s instructions' % (cspi[-1] if cspi else 'no'))
            failures += 1
        rows = [m.group(2) for m in map(ROW_LINE.match, text.splitlines()) if m]
        filled = sum(1 for r in rows[-24:] if r.strip())
        cursor = [(int(m.group(1)), int(m.group(2))) for m in map(STATION_LINE.search, text.splitlines()) if m]
        if filled < 10:
            print('FAIL: option 1000: the console should show the menu; %d rows hold text' % filled)
            failures += 1
        if not cursor or cursor[-1][0] < 16:
            print('FAIL: option 1000: the cursor should be on the option field near the bottom; got %s'
                  % (cursor[-1] if cursor else 'none'))
            failures += 1
        if failures == 0:
            print('selftest-5362: option 1000 shows the setup menu (%d rows, cursor at %d,%d), CSP/I %d '
                  'instructions' % (filled, cursor[-1][0], cursor[-1][1], cspi[-1]))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
