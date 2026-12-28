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
   On the way the checkout counts down on the console: five large digits,
   each drawn in reverse-image blanks and different from the one before.
   Then the run types 18 (United States) at the console, at once, as fast
   as the monitor queues keys: the option field must echo 1 and 8 where
   the cursor was.  Then Enter: the next menu must replace the first:
   three keys delivered, a full screen again, and the cursor on a
   different row.
3. The second run saves a snapshot at the menu, before the keys.  A third
   run loads it, types the same keys and steps as far: the CSP's status and
   the console screen must come out exactly as in the second run.
3a. A fourth run does the option 1000 checkout on the machine a 6157 tape
   comes with: a blank 60 MB fixed disk (data storage attachment 2 at A0)
   and an empty tape drive (device 2 at B0).  Its device walk tests
   attachment 2 with its wraps and the tape adapter, and it must reach the
   same menu: the CSP running, the controller's code running, a full
   screen with the cursor on the option field.
4. With --whole-setup (the ctest test selftest_5362_setup, labels firmware
   and slow) the option 0000 run and the restore check are left out, and
   with the continuation diskettes DSKT02 and DSKT03 as well, a run
   loads the menu snapshot and answers the whole Configure-Customize
   program as a US customer would: keyboard 23, location 3, the
   configuration and features confirmed (1, 1) and no feature to install
   (1).  It then changes diskettes when asked (2, 3, 2, 3), puts DSKT01
   back for the checkout program and ends the checkout (2).  Every answer
   and every diskette change must bring a new screen.  The program asks
   for diskette 2 twice and for diskette 3 twice, and both requests must
   look the same.  At the end the CSP must still be running, every key
   must have reached the controller, and the configuration must have been
   written: more than a thousand sectors on the fixed disk.  The run to the
   menu and on to the end is 1.74 billion CSP instructions, some four and a
   half minutes on a current host.

5. With --tape-setup (the ctest test selftest_5362_tape, labels firmware
   and slow) the machine is the 60 MB 5362 with a 6157 tape and a blank
   cartridge.  A first run takes option 1000 to the menu and saves a
   snapshot, which carries the cartridge.  A second run loads it, answers
   the whole setup as in 4, and at the checkout menu chooses the tape
   checkout instead of the end (2).  As the checkout asks, it plugs the
   wrap connector in (`set tape0 wrap on`) for the adapter's line test, plugs
   the drive back with a blank scratch cartridge for the drive tests, and
   then puts the cartridge in again write-protected.  Attn returns to the
   menu, and 3 ends the checkout.  Every step must bring a new screen, no
   step may end on an error's option field (the cursor on row 23), every
   key must reach the controller, the configuration must be on the fixed
   disk, the drive must have run the cartridge, and the scratch cartridge
   on the host must have been written.  About 2.1 billion CSP
   instructions after the menu, some five and a half minutes.

6. With --line (the ctest test selftest_5362_line, label firmware) the
   machine has the communications line card as well (`set machine
   csp-attachments slca-e`), and only the option 0000 run is made: it must
   end with SRC 194F as in 1.
7. With --line-setup (the ctest test selftest_5362_line_setup, labels
   firmware and slow) that machine takes option 1000: the checkout tests the
   card itself, start-stop characters last, and must reach the menu.  Then
   the whole setup as in 4, from a snapshot at the menu.

The checks look at machine state only (SRC, stop, cursor, how many rows
the screen fills, which cells are reverse-image blanks); no IBM screen
text is part of the repository.

Environment:
    SIM36                the sim36 executable (default build/linux/sim36)
    SIM36_FIRMWARE_5362  the 5362 ROS file, 8264791.bin; else the file is
                         looked for under SIM36_FIRMWARE_MEDIA
    SIM36_DSKT01         the customer setup diskette as an ImageDisk capture
                         (S36_130_DKST01_1.IMD, release 5.10)
    SIM36_DSKT02         the continuation diskettes, S36_131_DSKT02_2.IMD and
    SIM36_DSKT03         S36_132_DKT03_3.IMD; --whole-setup is skipped without
                         them
    SIM36_SELFTEST_KEEP  if set, a folder to keep the monitor output in
    SIM36_FIRMWARE_5362_PANEL  the panel card's program, 2462239.bin: the
                         panel is then the real one, which keys the option
                         at Service as an operator does (at Normal the
                         panel clears the option).  Without it the run
                         says 'set firmware 5362-panel none'.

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
SETUP_INSTRUCTIONS = 520000000
# The 60 MB machine with a tape tests two more units and shows the menu by
# about 540 million.
TAPE_SETUP_INSTRUCTIONS = 580000000
# With the communications line card the checkout tests it too.
LINE_SETUP_INSTRUCTIONS = 600000000
# The countdown: the console is looked at every million CSP instructions
# from COUNTDOWN_FROM to COUNTDOWN_TO.  A digit stays up about three seconds
# (some four million instructions) before the display is reset.
COUNTDOWN_FROM = 330000000
COUNTDOWN_TO = 480000000
COUNTDOWN_STEP = 1000000
COUNTDOWN_DIGITS = 5
# After the keys: time for the controller to echo them, and for the setup to
# take the option and write its next menu.
TYPE_INSTRUCTIONS = 3000000
NEXT_SCREEN_INSTRUCTIONS = 40000000
# The whole setup from the menu snapshot: (keys typed, or a diskette to put
# in the drive, then the millions of CSP instructions to run after Enter).
# The console is looked at every WHOLE_CHUNK of them, and the screen a step
# leads to is the last one; each wait is well past the time the screen took
# to settle (the gate prints those times).
WHOLE_SETUP = [('18', 40), ('23', 40), ('3', 40), ('1', 40), ('1', 40), ('1', 40),
               ('@DSKT02', 150), ('@DSKT03', 60), ('@DSKT02', 500), ('@DSKT03', 60),
               ('@DSKT01', 150), ('2', 40)]
WHOLE_CHUNK = 10
# The 60 MB machine with a tape: the same answers to the checkout menu, then
# its tape checkout (option 2 there) and the end (3).  '@wrap-on' plugs the
# wrap connector in, '@scratch' plugs the drive back with a blank scratch
# cartridge, '@protect' puts it back write-protected, '!Attn' presses Attn
# with no Enter.
TAPE_STEPS = WHOLE_SETUP[:-1] + [('2', 40), ('@wrap-on', 30), ('@scratch', 100), ('@protect', 100),
                                 ('!Attn', 30), ('3', 40)]
# The fixed disk and the tape drive, as `show csp` reports them.
WRITTEN_LINE = re.compile(r'drive \(\d+ MB\):.*, (\d+) sector\(s\) written')
MOTION_LINE = re.compile(r'QIC-02 drive:.*, (\d+) motion\(s\), (\d+) block\(s\) moved')
CSP_LINE = re.compile(r'^CSP: (\d+) instructions, level \S+, SRC ([0-9A-F]{4}), (.*)$')
CSP_I_LINE = re.compile(r'^CSP/I C0: (\d+) instructions')
STATION_LINE = re.compile(r'cursor (\d+),(\d+)')
DELIVERED_LINE = re.compile(r'(\d+) key\(s\) delivered')
ROW_LINE = re.compile(r'^ ?(\d+) \|(.*)\|$')
SIZE_LINE = re.compile(r'screen (\d+)x(\d+)')


def simulate(cmd, work, name):
    """Run one emulator process and return its output.  A process that
    ends with a code other than 0 (killed, crashed, or refused its script)
    is reported with its code and last lines, so a failed check after it
    shows why the run had nothing to check."""
    out = subprocess.run(cmd, cwd=work, capture_output=True, text=True, timeout=3000)
    text = out.stdout + out.stderr
    if out.returncode != 0:
        tail = '\n'.join(text.splitlines()[-15:])
        print('selftest-5362: the %s run ended with code %d; its last lines:\n%s' % (name, out.returncode, tail),
              file=sys.stderr)
    return text


def isolated(cmd):
    """The command, run where the station listeners (2301 and up while the
    multiplexer is off) cannot meet another process's ports, those of a
    parallel run of the same gate included: a private network namespace
    from netns-exec.py, else the shared port lock.  A gate that holds the
    lock already (SIM36_TEST_PORTS_ISOLATED=lock) runs one at a time."""
    if os.environ.get('SIM36_TEST_PORTS_ISOLATED') == 'lock':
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


def panel_line():
    """The panel card is used only when SIM36_FIRMWARE_5362_PANEL names its
    program (2462239.bin); otherwise it is left out explicitly, so files in
    the current folder never change the run."""
    panel = os.environ.get('SIM36_FIRMWARE_5362_PANEL', '')
    if panel:
        return 'set firmware 5362-panel "%s"\n' % os.path.abspath(panel)
    return 'set firmware 5362-panel none\n'


def run(sim, work, name, ros, diskette, option, instructions, after='', watch='', size='30M', tape=False, cards='default'):
    disk = os.path.join(work, name + '-disk.img')
    tape_line = 'attach tape0 "%s" new\n' % os.path.join(work, name + '.tap') if tape else ''
    script = os.path.join(work, name + '.sim')
    with open(script, 'w') as f:
        f.write('set terminal multiplex off\n'
                'set machine model 5362\n'
                'set machine csp-type microcode\n'
                'set machine ipl-source diskette\n'
                'set machine ipl-option %s\n'
                'set machine csp-attachments %s\n'
                'set firmware 5362 "%s"\n'
                '%s'
                'create disk0 "%s" %s --yes\n'
                'attach diskette0 "%s"\n'
                '%s'
                'ipl pause\n'
                '%s'
                'step %d\n'
                'show csp\n'
                'show console screen\n'
                '%s'
                'quit\n' % (option, cards, ros, panel_line(), disk, size, diskette, tape_line, watch, instructions, after))
    cmd = isolated([sim, '-s', script])
    text = simulate(cmd, work, name)
    keep = os.environ.get('SIM36_SELFTEST_KEEP', '')
    if keep:
        os.makedirs(keep, exist_ok=True)
        with open(os.path.join(keep, name + '.out'), 'w') as f:
            f.write(text)
    return text


def run_restored(sim, work, ros, checkpoint, keys):
    """Load the checkpoint and run `keys` on it; the ROS path is this
    host's, as it is for every restore."""
    script = os.path.join(work, 'restored.sim')
    with open(script, 'w') as f:
        f.write('set terminal multiplex off\n'
                'set firmware 5362 "%s"\n'
                '%s'
                'load snapshot "%s"\n'
                '%s'
                'quit\n' % (ros, panel_line(), checkpoint, keys))
    cmd = isolated([sim, '-s', script])
    text = simulate(cmd, work, 'restored')
    keep = os.environ.get('SIM36_SELFTEST_KEEP', '')
    if keep:
        with open(os.path.join(keep, 'restored.out'), 'w') as f:
            f.write(text)
    return text


def answer_run(sim, work, ros, checkpoint, disks, steps, name):
    """Load the menu snapshot and take `steps`: each an answer (keys, then
    Enter), a diskette to put in, a tape action or a lone key, then the
    millions of CSP instructions to run, the console shown every WHOLE_CHUNK
    of them.  Returns the output, each step's last screen, how long each
    took to settle and how many keys were sent."""
    script = ''
    keys = 0
    scratch = os.path.join(work, 'scratch.tap')
    for answer, wait in steps:
        enter = True
        if answer.startswith('@DSKT'):
            script += 'eject diskette0\nattach diskette0 "%s"\n' % disks[answer[1:]]
        elif answer == '@wrap-on':
            script += 'set tape0 wrap on\n'
        elif answer == '@scratch':
            script += 'set tape0 wrap off\nattach tape0 "%s" new\n' % scratch
        elif answer == '@protect':
            script += 'eject tape0\nattach tape0 "%s" ro\n' % scratch
        elif answer.startswith('!'):
            script += 'send console %s\n' % answer[1:]
            enter = False
            keys += 1
        else:
            script += 'type console %s\nstep %d\n' % (answer, TYPE_INSTRUCTIONS)
            keys += len(answer)
        if enter:
            script += 'send console Enter\n'
            keys += 1
        script += ('step %d\nshow console screen\n' % (WHOLE_CHUNK * 1000000)) * (wait // WHOLE_CHUNK)
        script += 'show csp\n'
    path = os.path.join(work, name + '.sim')
    with open(path, 'w') as f:
        f.write('set terminal multiplex off\nset firmware 5362 "%s"\n%sload snapshot "%s"\nshow csp\n%squit\n'
                % (ros, panel_line(), checkpoint, script))
    cmd = isolated([sim, '-s', path])
    text = simulate(cmd, work, name)
    keep = os.environ.get('SIM36_SELFTEST_KEEP', '')
    if keep:
        with open(os.path.join(keep, name + '.out'), 'w') as f:
            f.write(text)
    every = screens(text)
    if len(every) != sum(wait // WHOLE_CHUNK for _a, wait in steps):
        return text, None, None, keys
    shown, settled = [], []
    at = 0
    for _answer, wait in steps:
        chunk = every[at:at + wait // WHOLE_CHUNK]
        at += len(chunk)
        shown.append(chunk[-1])
        first = len(chunk)
        while first > 1 and chunk[first - 2][4] == chunk[-1][4]:
            first -= 1
        settled.append(first * WHOLE_CHUNK)
    return text, shown, settled, keys


def setup_checks(label, steps, shown, text, keys):
    """What the whole setup and the tape setup share: a new, full screen
    after every step, the repeated diskette requests alike, the CSP running,
    every key delivered and the configuration on the fixed disk."""
    failures = 0
    for i, (answer, _wait) in enumerate(steps):
        if i > 0 and shown[i][4] == shown[i - 1][4]:
            print('FAIL: %s: step %d (%s) left the screen as it was' % (label, i + 1, answer))
            failures += 1
        if shown[i][3] < 3:
            print('FAIL: %s: step %d (%s) shows a near-empty screen (%d rows)' % (label, i + 1, answer, shown[i][3]))
            failures += 1
    # The answer before each diskette change brings its request: diskette 2
    # after the feature screen (index 5) and after the first DSKT03 (7);
    # diskette 3 after each DSKT02 (6, 8).
    if shown[5][4] != shown[7][4]:
        print('FAIL: %s: the two requests for diskette 2 differ' % label)
        failures += 1
    if shown[6][4] != shown[8][4]:
        print('FAIL: %s: the two requests for diskette 3 differ' % label)
        failures += 1
    csp = last_csp(text)
    if csp is None or csp[2] != 'running':
        print('FAIL: %s: the CSP should still be running; got %s' % (label, csp,))
        failures += 1
    if shown[-1][2] != keys:
        print('FAIL: %s: %d keys should have reached the controller; %d did' % (label, keys, shown[-1][2]))
        failures += 1
    written = [int(m.group(1)) for m in map(WRITTEN_LINE.search, text.splitlines()) if m]
    if not written or written[-1] < 1000:
        print('FAIL: %s: the configuration should be on the fixed disk; %s sector(s) written'
              % (label, written[-1] if written else 'no'))
        failures += 1
    return failures, csp, written[-1] if written else 0


def whole_setup(sim, work, ros, checkpoint, disks):
    """The fourth run: the snapshot at the menu, then every answer and
    diskette change of WHOLE_SETUP, the CSP and the console shown after each.
    Returns the failures."""
    text, shown, settled, keys = answer_run(sim, work, ros, checkpoint, disks, WHOLE_SETUP, 'whole')
    if shown is None:
        print('FAIL: whole setup: the run stopped early; %d console screens' % len(screens(text)))
        return 1
    failures, csp, written = setup_checks('whole setup', WHOLE_SETUP, shown, text, keys)
    if failures == 0:
        print('selftest-5362: the whole setup runs to the end of the checkout: %d screens, %d keys, '
              '%d sectors written, %d CSP instructions' % (len(shown), keys, written, csp[0]))
    print('selftest-5362: millions of CSP instructions each step took to settle: %s'
          % ' '.join(str(n) for n in settled))
    return failures


def tape_setup(sim, work, ros, disks):
    """The 60 MB machine with a tape: to the menu with a blank cartridge in
    the drive, a snapshot, then the whole setup and the tape checkout from
    it.  Returns the failures."""
    checkpoint = os.path.join(work, 'tape-menu.s36')
    text = run(sim, work, 'tape-menu', ros, disks['DSKT01'], '1000', TAPE_SETUP_INSTRUCTIONS,
               'save snapshot "%s"\n' % checkpoint, size='60M', tape=True)
    if 'snapshot: saved' not in text:
        print('FAIL: 60 MB with tape: the snapshot at the menu was not saved')
        return 1
    text, shown, settled, keys = answer_run(sim, work, ros, checkpoint, disks, TAPE_STEPS, 'tape-setup')
    failures = 0
    # The snapshot carried the cartridge that was in the drive at the menu.
    first = text[text.find('sim36> show csp'):]
    if 'QIC-02 drive' not in first or 'no cartridge' in first.split('QIC-02 drive', 1)[1].splitlines()[0]:
        print('FAIL: 60 MB with tape: the restored machine has no cartridge in the drive')
        failures += 1
    if shown is None:
        print('FAIL: 60 MB with tape: the run stopped early; %d console screens' % len(screens(text)))
        return failures + 1
    more, csp, written = setup_checks('60 MB with tape', TAPE_STEPS, shown, text, keys)
    failures += more
    # A checkout error asks to bypass or retry on row 23, with the cursor
    # there; none of the tape steps may end on it.
    tape_from = len(WHOLE_SETUP) - 1
    for i in range(tape_from, len(TAPE_STEPS)):
        if shown[i][0] == 23:
            print('FAIL: 60 MB with tape: step %d (%s) ends on an error\'s option field'
                  % (i + 1, TAPE_STEPS[i][0]))
            failures += 1
    motion = [(int(m.group(1)), int(m.group(2))) for m in map(MOTION_LINE.search, text.splitlines()) if m]
    if not motion or motion[-1][0] < 2:
        print('FAIL: 60 MB with tape: the drive should have run the cartridge; %s' % (motion[-1:] or 'no drive',))
        failures += 1
    scratch = os.path.join(work, 'scratch.tap')
    if not os.path.isfile(scratch) or os.path.getsize(scratch) == 0:
        print('FAIL: 60 MB with tape: the scratch cartridge should have been written')
        failures += 1
    if failures == 0:
        print('selftest-5362: 60 MB with tape: the whole setup and the tape checkout run to the end of the '
              'checkout: %d screens, %d keys, %d sectors written, %d tape motion(s), %d CSP instructions'
              % (len(shown), keys, written, motion[-1][0], csp[0]))
    print('selftest-5362: 60 MB with tape: millions of CSP instructions each step took to settle: %s'
          % ' '.join(str(n) for n in settled))
    return failures


def line_setup(sim, work, ros, disks):
    """The machine with the communications line card: to the menu, a
    snapshot, then the whole setup from it.  Returns the failures."""
    checkpoint = os.path.join(work, 'line-menu.s36')
    text = run(sim, work, 'line-menu', ros, disks['DSKT01'], '1000', LINE_SETUP_INSTRUCTIONS,
               'save snapshot "%s"\n' % checkpoint, cards='slca-e')
    csp = last_csp(text)
    shown = screens(text)
    if csp is None or csp[2] != 'running' or not shown or shown[-1][3] < 10 or shown[-1][0] < 16:
        print('FAIL: line card: option 1000 should show the menu; CSP %s, %s'
              % (csp, 'cursor %d,%d, %d rows' % (shown[-1][0], shown[-1][1], shown[-1][3]) if shown else 'no screen'))
        return 1
    if 'communications line card' not in text or 'snapshot: saved' not in text:
        print('FAIL: line card: the machine should have the card, and a snapshot at the menu')
        return 1
    print('selftest-5362: with the line card option 1000 shows the setup menu (%d rows, cursor at %d,%d)'
          % (shown[-1][3], shown[-1][0], shown[-1][1]))
    text, shown, _, keys = answer_run(sim, work, ros, checkpoint, disks, WHOLE_SETUP, 'line-setup')
    if shown is None:
        print('FAIL: line card: the run stopped early; %d console screens' % len(screens(text)))
        return 1
    failures, csp, written = setup_checks('line card', WHOLE_SETUP, shown, text, keys)
    if failures == 0:
        print('selftest-5362: with the line card the whole setup runs to the end of the checkout: %d screens, '
              '%d keys, %d sectors written, %d CSP instructions' % (len(shown), keys, written, csp[0]))
    return failures


def tail(text):
    """What the last `show csp` and the screen after it print."""
    at = text.rfind('sim36> show csp')
    return [l for l in text[at:].splitlines() if not l.startswith('sim36>')] if at >= 0 else None


def screen_rows(lines, at):
    """The numbered rows of a `show console screen` that starts after line `at`:
    24 of them, or 27 when the station's screen is 27 x 132."""
    rows = []
    for line in lines[at + 1:at + 28]:
        m = ROW_LINE.match(line)
        if not m or int(m.group(1)) != len(rows) + 1:
            break
        rows.append(m)
    return rows


def screens(text):
    """Each `show console screen` in the output: (cursor row, cursor column, keys
    delivered, rows holding text, the rows' text, (rows, columns) of the
    station's screen)."""
    found = []
    lines = text.splitlines()
    for i, line in enumerate(lines):
        c = STATION_LINE.search(line)
        if not c or 'twinax display station' not in line:
            continue
        d = DELIVERED_LINE.search(line)
        rows = [m.group(2) for m in screen_rows(lines, i)]
        z = SIZE_LINE.search(line)
        size = (int(z.group(1)), int(z.group(2))) if z else (24, 80)
        found.append((int(c.group(1)), int(c.group(2)), int(d.group(1)) if d else 0,
                      sum(1 for r in rows if r.strip()), rows, size))
    return found


def block_screens(text):
    """Each `show console screen blocks` in the output, as the set of cells
    (row, column) that hold a reverse-image blank."""
    found = []
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if not line.startswith('console: twinax display station'):
            continue
        command = next((p for p in reversed(lines[:i]) if p.startswith('sim36>')), '')
        if not command.endswith('show console screen blocks'):
            continue
        cells = set()
        for m in screen_rows(lines, i):
            cells.update((int(m.group(1)), c) for c, ch in enumerate(m.group(2)) if ch == '#')
        found.append(frozenset(cells))
    return found


def digit_draws(shots):
    """How many times a new block pattern came up: a non-empty pattern that
    differs from the last non-empty one."""
    draws = []
    for cells in shots:
        if cells and (not draws or cells != draws[-1]):
            draws.append(cells)
    return draws


def last_csp(text):
    found = None
    for line in text.splitlines():
        m = CSP_LINE.match(line)
        if m:
            found = (int(m.group(1)), m.group(2), m.group(3))
    return found


def tape_machine(sim, work, ros, diskette):
    """Option 1000 on a 60 MB 5362 with a tape drive must reach the menu."""
    text = run(sim, work, 'tape', ros, diskette, '1000', TAPE_SETUP_INSTRUCTIONS, size='60M', tape=True)
    failures = 0
    csp = last_csp(text)
    if csp is None or csp[2] != 'running':
        print('FAIL: 60 MB with tape, option 1000: the CSP should still be running; got %s' % (csp,))
        failures += 1
    cspi = [int(m.group(1)) for m in map(CSP_I_LINE.match, text.splitlines()) if m]
    if not cspi or cspi[-1] < 1000000:
        print('FAIL: 60 MB with tape, option 1000: the controller code should be running on the CSP/I')
        failures += 1
    shown = screens(text)
    if not shown or shown[-1][3] < 10 or shown[-1][0] < 16:
        print('FAIL: 60 MB with tape, option 1000: the console should show the menu with the cursor on '
              'the option field; got %s' % (shown[-1][:4] if shown else 'no screen',))
        failures += 1
    if failures == 0:
        print('selftest-5362: 60 MB with tape, option 1000 passes the device walk and shows the setup menu '
              '(%d rows, cursor at %d,%d) at %d CSP instructions'
              % (shown[-1][3], shown[-1][0], shown[-1][1], csp[0]))
    return failures


def main():
    sim = os.path.abspath(os.environ.get('SIM36', os.path.join('build', 'linux', 'sim36')))
    ros = find_ros()
    diskette = os.environ.get('SIM36_DSKT01', '')
    if ros is None or not diskette or not os.path.isfile(diskette):
        print('skipped: set SIM36_FIRMWARE_5362 (or SIM36_FIRMWARE_MEDIA) and SIM36_DSKT01 '
              '(docs/hardware-csp.md, "Verifying the self-test diskettes")')
        return SKIP
    whole = '--whole-setup' in sys.argv[1:]
    tape = '--tape-setup' in sys.argv[1:]
    line = '--line' in sys.argv[1:]
    line_whole = '--line-setup' in sys.argv[1:]
    disks = {'DSKT01': diskette, 'DSKT02': os.environ.get('SIM36_DSKT02', ''),
             'DSKT03': os.environ.get('SIM36_DSKT03', '')}
    if (whole or tape or line_whole) and not all(os.path.isfile(d) for d in disks.values()):
        print('skipped: the whole setup needs SIM36_DSKT02 and SIM36_DSKT03 as well')
        return SKIP
    failures = 0
    work = tempfile.mkdtemp(prefix='sim36-selftest-')
    if tape or line_whole:
        try:
            failures = (tape_setup if tape else line_setup)(sim, work, ros, disks)
        finally:
            shutil.rmtree(work, ignore_errors=True)
        return 1 if failures else 0
    try:
        if not whole:
            text = run(sim, work, 'determination', ros, diskette, '0000', DETERMINATION_LIMIT,
                       cards='slca-e' if line else 'default')
            csp = last_csp(text)
            if csp is None or csp[1] != '194F' or 'processor wait' not in csp[2]:
                print('FAIL: option 0000 should end in a processor wait with SRC 194F; got %s' % (csp,))
                failures += 1
            else:
                print('selftest-5362: option 0000 ends with SRC 194F after %d CSP instructions%s'
                      % (csp[0], ' with the line card' if line else ''))
            if line:
                if 'communications line card' not in text:
                    print('FAIL: the machine should have the communications line card')
                    failures += 1
                return 1 if failures else 0

        keys = ('type console 18\n'
                'step %d\n'
                'show console screen\n'
                'send console Enter\n'
                'step %d\n'
                'show csp\n'
                'show console screen\n' % (TYPE_INSTRUCTIONS, NEXT_SCREEN_INSTRUCTIONS))
        checkpoint = os.path.join(work, 'menu.s36')
        after = 'save snapshot "%s"\n' % checkpoint + keys
        watch = 'step %d\n' % COUNTDOWN_FROM
        for _ in range((COUNTDOWN_TO - COUNTDOWN_FROM) // COUNTDOWN_STEP):
            watch += 'step %d\nshow console screen blocks\n' % COUNTDOWN_STEP
        text = run(sim, work, 'setup', ros, diskette, '1000', SETUP_INSTRUCTIONS - COUNTDOWN_TO, after, watch)
        draws = digit_draws(block_screens(text))
        if len(draws) != COUNTDOWN_DIGITS:
            print('FAIL: option 1000: the checkout should draw %d countdown digits; it drew %d'
                  % (COUNTDOWN_DIGITS, len(draws)))
            failures += 1
        else:
            print('selftest-5362: option 1000 counts down with %d digits (%s reverse-image cells)'
                  % (len(draws), ', '.join(str(len(d)) for d in draws)))
        if 'snapshot: saved' not in text:
            print('FAIL: option 1000: the snapshot at the menu was not saved')
            failures += 1
        elif whole:
            failures += whole_setup(sim, work, ros, checkpoint, disks)
        else:
            restored = run_restored(sim, work, ros, checkpoint, keys)
            if 'snapshot: restored' not in restored:
                print('FAIL: the snapshot taken at the menu does not restore')
                failures += 1
            elif tail(restored) != tail(text):
                print('FAIL: after a restore at the menu, the keys lead somewhere else than in the straight run')
                failures += 1
            else:
                print('selftest-5362: restored at the menu, the keys reach the same screen and CSP state')
        csp = last_csp(text)
        if csp is None or csp[2] != 'running':
            print('FAIL: option 1000: the CSP should still be running; got %s' % (csp,))
            failures += 1
        cspi = [int(m.group(1)) for m in map(CSP_I_LINE.match, text.splitlines()) if m]
        if not cspi or cspi[-1] < 1000000:
            print('FAIL: option 1000: the work station controller code should be running on the CSP/I; '
                  'it ran %s instructions' % (cspi[-1] if cspi else 'no'))
            failures += 1
        shown = screens(text)
        if len(shown) < 3:
            print('FAIL: option 1000: expected three console screens, got %d' % len(shown))
            failures += 1
        else:
            menu, typed, after_keys = shown[-3], shown[-2], shown[-1]
            # The controller echoes the typed digits in the option field,
            # from where the cursor was on the menu.
            row = typed[4][menu[0] - 1] if 0 < menu[0] <= len(typed[4]) else ''
            echo = row[menu[1] - 1:menu[1] + 1]
            if echo != '18':
                print('FAIL: option 1000: the option field should echo 18; it shows %r' % echo)
                failures += 1
            if menu[3] < 10:
                print('FAIL: option 1000: the console should show the menu; %d rows hold text' % menu[3])
                failures += 1
            if menu[0] < 16:
                print('FAIL: option 1000: the cursor should be on the option field near the bottom; got %d,%d'
                      % (menu[0], menu[1]))
                failures += 1
            if after_keys[2] != 3:
                print('FAIL: option 1000: 1, 8 and Enter should reach the controller; %d key(s) delivered'
                      % after_keys[2])
                failures += 1
            if after_keys[3] < 10 or after_keys[0] == menu[0]:
                print('FAIL: option 1000: after 18 and Enter the next menu should replace the first; '
                      '%d rows hold text, cursor row %d (menu: %d)' % (after_keys[3], after_keys[0], menu[0]))
                failures += 1
            if not whole:
                failures += tape_machine(sim, work, ros, diskette)
            if failures == 0:
                print('selftest-5362: option 1000 shows the setup menu (%d rows, cursor at %d,%d), CSP/I %d '
                      'instructions; after 18 and Enter the next menu (%d rows, cursor at %d,%d)'
                      % (menu[3], menu[0], menu[1], cspi[-1], after_keys[3], after_keys[0], after_keys[1]))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
