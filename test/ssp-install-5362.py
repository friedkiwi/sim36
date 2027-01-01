#!/usr/bin/env python3
"""SSP installed on a 5362 running IBM's own microcode, and IPLed from disk.

The ctest test ssp_install_5362 (labels firmware and slow).  It runs on the
microcode CSP from power-on, in stages, each a run of the emulator that
starts from the checkpoint the stage before saved:

1. setup     IPL option 1000 from the customer setup diskette onto a blank
             fixed disk (30 MB), to the Configure-Customize program's first
             menu (selftest-5362.py's second run).
2. customize the whole Configure-Customize program answered as a US
             customer would, with DSKT02 and DSKT03 when asked, to the end of
             its checkout (selftest-5362.py --whole-setup); then SSP volume
             01 in the drive, panel function 2 (Reload) and Load.  It ends at
             the SSP generation and reload sign-on panel.
3. reload    No to loading the functional microcode, then Enter through the
             diagnostics for the empty system area, and every volume SSP asks
             for in turn, to the panel that says generation is complete.
4. ipl       the diskette out, panel function 1, option 0000 keyed (the
             machine was set up with the setup's 1000) and Load: the IPL
             from the disk SSP was just generated on, to SSP's IPL sign-on
             panel.
5. session   the first sign-on, as docs/installing-ssp-5.1.md does it on the
             native machine (user OPER, date 121687, time 120000), through
             SSP's IPL procedure to its main menu, then one harmless command
             (STATUS), whose display waits for the next command.  After the
             checkpoint, SYSLIST CRT and CATALOG: SSP lists the disk on a 27 x 132 screen,
             and Enter at its prompt brings back the 24 x 80 menu.
             Its heading rows hold no stray pieces of other headings.  Then
             BLDLIBR TESTLIB,40 twice: the first builds the library (the
             user VTOC, as `vtoc user` reads it from the disk, gains a
             TESTLIB library entry) and the menu comes back; the second is
             refused (a SYS-2554 message waits, and the VTOC still holds the
             one entry).

6. twx1      stage 4's checkpoint again, with bus 0 a TWX1 cable and a
             stand-in terminal (sim36_twx1_terminal) on it in place of the
             built-in console: the controller finds it, SSP draws the sign-on
             panel on it, the cable is unplugged for four seconds and plugged
             in again, and the same sign-on typed at the terminal reaches the
             same main menu.  In real time, some 50 seconds; left out without
             SIM36_TWX1_TERMINAL.
7. diskettes from the session checkpoint, twice at the same time: INIT with
             FORMAT on a diskette of 1024-byte sectors, and with FORMAT2 on
             one of 256-byte sectors, so both change the layout.  Then
             BLDLIBR and SAVELIBR of TESTLIB to it, an export and an eject.
             A second run from the same checkpoint, whose disk has no
             TESTLIB, gets the diskette (the image, or the exported ImageDisk
             file) and RESTLIBR brings the library back.

With --line the machine has the communications line card (`set machine
csp-attachments slca-e`), which the setup and the Reload then test, and the run
ends after stage 5.  It is run by hand, not by ctest; give it a checkpoint
folder of its own.

The customize stage and the reload stage share a session on purpose: what
Configure-Customize writes for the customer engineer is kept in the
machine, not in the disk image file, so the disk is carried from stage to
stage inside the checkpoints.

Every check looks at machine state only: the panel SRC and whether the CSP
runs, where the console's cursor is, how many rows the screen fills, its
input fields, how many keys reached the controller, whether a screen
changed, and the diskette and disk traffic counts.  No IBM screen text is
part of the repository.

With --60m the fixed disk is 60 MB, a drive at another address whose
adapter tests the microcode runs only there.  Also by hand, and with a
checkpoint folder of its own.

With SIM36_SSP_INSTALL_CHECKPOINTS set to a folder, each stage's checkpoint
is kept there and a later run starts from the last one it finds (delete
the folder to start over); a stage that fails leaves its output there too.

Environment (all IBM's, never part of the repository):
    SIM36                the sim36 executable (default build/linux/sim36)
    SIM36_FIRMWARE_5362  the 5362 ROS, 8264791.bin (or SIM36_FIRMWARE_MEDIA)
    SIM36_DSKT01..03     the customer setup diskettes as ImageDisk captures
    SIM36_SSP_MEDIA      a folder holding the 8-inch SSP 5.1 (5727-SS1 R5 M1)
                         volumes as ImageDisk captures: S36_144-S36_154 of
                         bitsavers' System/S36_R05.zip.  Volume n is the file
                         whose label names it at level 5.1, whatever the file
                         is called, so the zip's R5 M0 set (S36_158 on) can
                         sit in the same folder
    SIM36_FIRMWARE_5362_PANEL  optional: the panel card's program
    SIM36_TWX1_TERMINAL  optional: the stand-in terminal, for stage 6

Without any of them the gate is skipped (77).
"""
import concurrent.futures
import importlib.util
import os
import shutil
import socket
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location('selftest5362', os.path.join(HERE, 'selftest-5362.py'))
st = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(st)

SKIP = 77

# Millions of CSP instructions.  A stage looks at the console every CHUNK
# while it waits, and a step's screen is the last one it saw.
CHUNK = 10
# The Reload from Load to its sign-on panel.
RELOAD_TO_SIGNON = 560
# More with the communications line card, whose tests take their time.
LINE_TESTS = 100
# After N and Enter on the sign-on panel: the diagnostics panel.
SIGNON_TO_MESSAGES = 30
# Enter on the diagnostics: SSP formats its part of the disk and reads
# volume 01, then asks for volume 02.
FIRST_VOLUME = 700
# Each later volume.
NEXT_VOLUME = 260
# The SSP volumes SSP asks for, in order.
VOLUMES = [2, 5, 6, 7]
# Setup diskettes SSP asks for after the last volume, in order, to install
# the CSP microcode again.  A disk whose microcode the setup wrote whole
# needs none (a damaged one had SSP ask for DSKT03 and DSKT02 here).
MICROCODE = []
# The IPL from disk to the IPL sign-on panel.
DISK_IPL = 900
# The sign-on's fields, typed; then from Enter to the main menu (SSP's IPL
# procedure rebuilds its files first), and a command's display.
TYPE_FIELDS = 10
SIGNON_TO_MENU = 100
COMMAND = 40
# CATALOG from Enter to the end of its listing, which waits at a prompt.
LISTING = 20
# BLDLIBR from Enter to the menu (or its message) again.
BUILD = 60
# INIT with a format from Enter to the menu, and SAVELIBR or RESTLIBR.
FORMAT_DISKETTE = 200
SAVE_LIBRARY = 80
# INIT's option, the sector size the diskette starts with, the image's size
# after it, and the file the second run reads.
FORMATS = [('FORMAT', 1024, 1021696, 'img'), ('FORMAT2', 256, 1255168, 'imd')]
VOLUME = 'NEWVOL'
# The library BLDLIBR builds, our own name, and the native gates' message
# ID for a library or file that already exists.
LIBRARY = 'TESTLIB'
EXISTS = 'SYS-2554'


def ebcdic(b):
    return b.decode('cp037', errors='replace')


def imd_label_owner(path):
    """The owner field of an ImageDisk capture's volume label (VOL1 on the
    label track), or None.  The owner of an SSP volume ends with its
    volume number."""
    try:
        with open(path, 'rb') as f:
            d = f.read()
        i = d.index(b'\x1a') + 1
        while i + 5 <= len(d):
            _mode, _cyl, head, count, size = d[i:i + 5]
            i += 5
            numbers = d[i:i + count]
            i += count
            if head & 0x80:
                i += count
            if head & 0x40:
                i += count
            length = 128 << size
            for _k in range(count):
                kind = d[i]
                i += 1
                if kind == 0:
                    continue
                if kind % 2 == 1:
                    data = d[i:i + length]
                    i += length
                else:
                    data = bytes([d[i]]) * length
                    i += 1
                if data[:4] == 'VOL1'.encode('cp037'):
                    return ebcdic(data[37:51]).strip()
            del numbers
    except (OSError, ValueError, IndexError):
        return None
    return None


def ssp_volumes(folder):
    found = {}
    if not folder or not os.path.isdir(folder):
        return found
    for name in sorted(os.listdir(folder)):
        if not name.lower().endswith('.imd'):
            continue
        path = os.path.join(folder, name)
        owner = imd_label_owner(path)
        # The owner: the product (5727-SS1, SSP for the 5360/5362; the same
        # zip holds other products' release 5.1 volumes), the level (51 for
        # release 5.1), and Vnn.
        if (owner and owner.startswith('5727SS1') and owner[7:9] == '51' and owner[-3:-2] == 'V'
                and owner[-2:].isdigit()):
            found.setdefault(int(owner[-2:]), path)
    return found


def stage_script(ros, start, body):
    return ('set terminal multiplex off\nset firmware 5362 "%s"\n%sload snapshot "%s"\n%squit\n'
            % (ros, st.panel_line(), start, body))


def wait(millions):
    return ('step %d\nshow console screen\n' % (CHUNK * 1000000)) * (millions // CHUNK) + 'show csp\n'


def run_stage(sim, work, keep, name, ros, start, body):
    script = os.path.join(work, name + '.sim')
    with open(script, 'w') as f:
        f.write(stage_script(ros, start, body))
    text = st.simulate(st.isolated([sim, '-s', script]), work, name)
    if keep:
        with open(os.path.join(keep, name + '.out'), 'w') as f:
            f.write(text)
    return text


MSP_INSTRUCTIONS = __import__('re').compile(r"\binstructions=(\d+)")
USER_VTOC = __import__('re').compile(r"^-- user VTOC \(block \d+\), (\d+) entries --$")


def user_vtocs(text):
    """Each `vtoc user` in the output: the entry count and the entries'
    (name, kind) pairs."""
    found, lines = [], text.splitlines()
    for i, line in enumerate(lines):
        m = USER_VTOC.match(line)
        if not m:
            continue
        count = int(m.group(1))
        entries = [tuple(l.split()[:2]) for l in lines[i + 1:i + 1 + count]]
        found.append((count, entries))
    return found


def message_id(rows):
    """The first SYS-nnnn message ID on a screen, as the native gates take it."""
    return next((w for r in rows for w in r.split() if w.startswith('SYS-')), None)


def twx1_session(sim, terminal, work, ros, checkpoint):
    """Sign on at a terminal on a TWX1 cable, from the IPL sign-on panel.
    Returns the terminal's exit code, its output and the monitor's."""
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
    script = os.path.join(work, 'twx1.sim')
    with open(script, 'w') as f:
        # The checkpoint has the panel card's program running when the gate has it.
        panel = os.environ.get('SIM36_FIRMWARE_5362_PANEL')
        if panel:
            f.write('set firmware 5362-panel "%s"\n' % panel)
        f.write('set terminal multiplex off\nset firmware 5362 "%s"\nset terminal twx1 0 listen 127.0.0.1:%d\n'
                'load snapshot "%s"\nstart\n' % (ros, port, checkpoint))
    keys = ['settle 20 5', 'screen', 'unplug', 'sleep 4', 'plug', 'sleep 1', 'settle 20 5', 'screen', 'type OPER'] + \
        ['send Tab'] * 4 + ['type 121687', 'type 120000', 'sleep 2', 'send Enter', 'sleep 20', 'settle 20 5', 'screen']
    out = os.path.join(work, 'twx1.out')
    with open(out, 'w') as log:
        machine = subprocess.Popen([sim, '-c', script], cwd=work, stdin=subprocess.PIPE, stdout=log,
                                   stderr=subprocess.STDOUT, text=True)
        try:
            typed = subprocess.run([terminal, str(port), '0'], input='\n'.join(keys) + '\n', capture_output=True,
                                   text=True, timeout=180)
            machine.communicate('stop\nshow csp\nquit\n', timeout=60)
        finally:
            if machine.poll() is None:
                machine.kill()
                machine.wait()
    with open(out) as log:
        return typed.returncode, typed.stdout + typed.stderr, log.read()


def twx1_failure(result, menu):
    """What is wrong with stage 6's run, or None."""
    code, shown, _ = result
    status = [l for l in shown.splitlines() if l.startswith('twinax display station')]
    failed = [l for l in shown.splitlines() if l.startswith('FAIL')]
    if code != 0 or len(status) != 3:
        return 'the terminal ended with code %d: %s' % (code, failed or shown[-300:])
    cursors = [tuple(map(int, st.STATION_LINE.search(l).groups())) for l in status]
    keys = int(st.DELIVERED_LINE.search(status[2]).group(1))
    if cursors[1] != cursors[0]:
        return 'the panel should come back after the cable does; cursor %s, was %s' % (cursors[1], cursors[0])
    if keys != 21 or cursors[2] != (menu[0], menu[1]):
        return 'the sign-on should reach the main menu; %d keys delivered (21 typed), cursor %s, menu %s' \
            % (keys, cursors[2], (menu[0], menu[1]))
    if '0 unmodelled commands' not in status[2]:
        return 'commands the terminal does not know: ' + status[2]
    return None


def diskette_stage(sim, work, keep, ros, session, option, sectors, size, again):
    """INIT, SAVELIBR, eject, insert and RESTLIBR with one format; returns
    the failures."""
    name = 'diskette-' + option.lower()
    path = lambda kind: os.path.join(work, '%s.%s' % (name, kind))

    def command(text, millions):
        return ('type console %s\nstep %d\nsend console Enter\n' % (text, TYPE_FIELDS * 1000000) + wait(millions))

    body = 'create diskette0 "%s" 8 %d --yes\n' % (path('img'), sectors)
    body += command('INIT %s,SIM36GT,%s' % (VOLUME, option), FORMAT_DISKETTE)
    body += command('BLDLIBR %s,40' % LIBRARY, BUILD)
    body += command('SAVELIBR %s,1,%s' % (LIBRARY, VOLUME), SAVE_LIBRARY) + 'vtoc user\n'
    body += 'export diskette0 "%s"\neject diskette0\n' % path('imd')
    text = run_stage(sim, work, keep, name + '-save', ros, session, body)
    messages = [m for m in (message_id(s[4]) for s in st.screens(text)) if m]
    vtocs = user_vtocs(text)
    if messages or len(vtocs) != 1 or (LIBRARY, 'Library') not in vtocs[0][1]:
        return ['%s: INIT, BLDLIBR and SAVELIBR should end without a message; got %s, VTOC %s'
                % (option, messages[:1], vtocs)]
    with open(path('img'), 'rb') as f:
        image = f.read()
    failures = []
    # The volume label is record 7 of the label track, the data set labels
    # are records 8 to 26, all of 128 bytes.
    label = [ebcdic(image[(r - 1) * 128:r * 128]) for r in range(1, 27)]
    names = [l[5:22].strip() for l in label[7:] if l.startswith('HDR1')]
    if len(image) != size or label[6][:10] != 'VOL1' + VOLUME:
        failures.append('%s: the image should be %d bytes of volume %s; %d bytes, %r'
                        % (option, size, VOLUME, len(image), label[6][:10]))
    if names != [LIBRARY] or any(not l.startswith('D ') for l in label[8:]):
        failures.append('%s: the label track should hold %s alone; %s' % (option, LIBRARY, names))
    if not os.path.isfile(path('imd')):
        failures.append('%s: export diskette0 wrote no file' % option)
    if failures:
        return failures
    body = 'vtoc user\neject diskette0\nattach diskette0 "%s"\n' % path(again)
    body += command('RESTLIBR %s' % LIBRARY, SAVE_LIBRARY) + 'vtoc user\n'
    text = run_stage(sim, work, keep, name + '-restore', ros, session, body)
    messages = [m for m in (message_id(s[4]) for s in st.screens(text)) if m]
    held = [(LIBRARY, 'Library') in v[1] for v in user_vtocs(text)]
    if messages or held != [False, True]:
        failures.append('%s: RESTLIBR from the .%s should add %s without a message; got %s, in the VTOC before '
                        'and after: %s' % (option, again, LIBRARY, messages[:1], held))
    return failures


def main():
    sim = os.path.abspath(os.environ.get('SIM36', os.path.join('build', 'linux', 'sim36')))
    ros = st.find_ros()
    disks = {k: os.environ.get('SIM36_' + k, '') for k in ('DSKT01', 'DSKT02', 'DSKT03')}
    volumes = ssp_volumes(os.environ.get('SIM36_SSP_MEDIA', ''))
    needed = [1] + VOLUMES
    if ros is None or not all(os.path.isfile(p) for p in disks.values()) or not all(v in volumes for v in needed):
        print('skipped: set SIM36_FIRMWARE_5362, SIM36_DSKT01..03 and SIM36_SSP_MEDIA (8-inch SSP 5.1 volumes %s; '
              'docs/hardware-csp.md, "Installing SSP on the microcode CSP")' % ', '.join('%02d' % v for v in needed))
        return SKIP
    line = '--line' in sys.argv[1:]
    disk = '60M' if '--60m' in sys.argv[1:] else '30M'
    keep = os.environ.get('SIM36_SSP_INSTALL_CHECKPOINTS', '')
    if keep:
        os.makedirs(keep, exist_ok=True)
    work = tempfile.mkdtemp(prefix='sim36-ssp-install-')
    folder = keep or work
    point = lambda n: os.path.join(folder, n + '.s36')
    # A stage saves under a working name and the checkpoint takes its real
    # name only once the stage's checks pass, so a failed stage is run again.
    pending = lambda n: os.path.join(folder, n + '-pending.s36')

    def accept(n):
        os.replace(pending(n), point(n))
    failures = 0
    try:
        # 1. setup, to the menu checkpoint.
        if not os.path.isfile(point('menu')):
            text = st.run(sim, work, 'setup', ros, disks['DSKT01'], '1000',
                          st.LINE_SETUP_INSTRUCTIONS if line else
                          st.TAPE_SETUP_INSTRUCTIONS if disk == '60M' else st.SETUP_INSTRUCTIONS,
                          'save snapshot "%s"\n' % point('menu'), size=disk, cards='slca-e' if line else 'default')
            if 'snapshot: saved' not in text:
                print('FAIL: setup: no checkpoint at the Configure-Customize menu')
                return 1
            if line and 'communications line card' not in text:
                print('FAIL: setup: the machine should have the communications line card')
                return 1
            print('ssp-install-5362: setup reaches the menu')

        # 2. customize to the end of the checkout, then the Reload to its
        # sign-on panel.
        if not os.path.isfile(point('signon')):
            body = ''
            for answer, millions in st.WHOLE_SETUP:
                if answer.startswith('@'):
                    body += 'eject diskette0\nattach diskette0 "%s"\n' % disks[answer[1:]]
                else:
                    body += 'type console %s\nstep %d\n' % (answer, st.TYPE_INSTRUCTIONS)
                body += 'send console Enter\nstep %d\n' % (millions * 1000000)
            body += ('eject diskette0\nattach diskette0 "%s"\nset panel function 2\npress panel load\nstop\n'
                     % volumes[1])
            body += wait(RELOAD_TO_SIGNON + (LINE_TESTS if line else 0))
            body += 'save snapshot "%s"\n' % pending('signon')
            text = run_stage(sim, work, keep, 'customize', ros, point('menu'), body)
            shown = st.screens(text)
            csp = st.last_csp(text)
            if 'snapshot: saved' not in text or not shown or csp is None or csp[2] != 'running':
                print('FAIL: customize and Reload: no sign-on panel (CSP %s)' % (csp,))
                return 1
            signon = shown[-1]
            # The sign-on panel: a filled screen, the cursor on its first
            # input field, the user ID's.
            if signon[3] < 5 or signon[0] < 4:
                print('FAIL: Reload: the sign-on panel should fill the screen with the cursor on its first field; '
                      'got %d rows, cursor %d,%d' % (signon[3], signon[0], signon[1]))
                return 1
            accept('signon')
            print('ssp-install-5362: customize and Reload reach the sign-on panel (%d rows, cursor %d,%d), CSP %d'
                  % (signon[3], signon[0], signon[1], csp[0]))

        # 3. reload, through every volume, to generation complete.
        if not os.path.isfile(point('generated')):
            body = 'send console Tab\nstep 2000000\ntype console N\nsend console Enter\n' + wait(SIGNON_TO_MESSAGES)
            body += 'send console Enter\n' + wait(FIRST_VOLUME)
            media = [volumes[v] for v in VOLUMES] + [disks[k] for k in MICROCODE]
            for path in media:
                body += 'eject diskette0\nattach diskette0 "%s"\nsend console Enter\n' % path + wait(NEXT_VOLUME)
            body += 'save snapshot "%s"\n' % pending('generated')
            text = run_stage(sim, work, keep, 'reload', ros, point('signon'), body)
            shown = st.screens(text)
            csp = st.last_csp(text)
            # One screen per wait; the last of each step must differ from
            # the step before's.
            per = [SIGNON_TO_MESSAGES, FIRST_VOLUME] + [NEXT_VOLUME] * (len(VOLUMES) + len(MICROCODE))
            if len(shown) != sum(p // CHUNK for p in per):
                print('FAIL: reload: the run stopped early; %d console screens' % len(shown))
                return 1
            last, at = [], 0
            for p in per:
                at += p // CHUNK
                last.append(shown[at - 1])
            for i in range(1, len(last)):
                if last[i][4] == last[i - 1][4]:
                    print('FAIL: reload: step %d left the screen as it was' % (i + 1))
                    failures += 1
            # Each SSP volume request is the same panel with another number:
            # the same cursor and the same rows holding text, but for one
            # message row (a request for the next volume in order has one, a
            # request that skips volumes has none).
            requests = last[1:len(VOLUMES) + 1]

            def text_rows(r):
                return {i for i, row in enumerate(r[4]) if row.strip()}

            if any(r[0] != requests[0][0] or len(text_rows(r) ^ text_rows(requests[0])) > 1 for r in requests):
                print('FAIL: reload: the volume requests should share one layout')
                failures += 1
            if csp is None or csp[2] != 'running':
                print('FAIL: reload: the CSP should run on; CSP %s' % (csp,))
                failures += 1
            if failures:
                return 1
            accept('generated')
            print('ssp-install-5362: the Reload reads volumes 01, %s to generation complete, CSP %d'
                  % (', '.join('%02d' % v for v in VOLUMES), csp[0]))

        # 4. the IPL from disk.
        if not os.path.isfile(point('ipl')):
            body = 'eject diskette0\nset panel function 1\nset panel data 0000\npress panel load\nstop\n' + wait(DISK_IPL)
            body += 'show cpu\nsave snapshot "%s"\n' % pending('ipl')
            text = run_stage(sim, work, keep, 'ipl', ros, point('generated'), body)
            shown = st.screens(text)
            csp = st.last_csp(text)
            if csp is None or csp[2] != 'running' or not shown:
                print('FAIL: disk IPL: the CSP should be running at the sign-on panel; got %s' % (csp,))
                return 1
            signon = shown[-1]
            msp = [int(m.group(1)) for m in MSP_INSTRUCTIONS.finditer(text)]
            # The IPL sign-on panel: SSP itself runs on the MSP, the panel fills
            # the screen and waits with the cursor in its first input field, and
            # the last screens are the same (it waits for the operator).
            if signon[3] < 5 or signon[0] < 4 or signon[1] < 2:
                print('FAIL: disk IPL: the IPL sign-on panel should fill the screen with the cursor in a field; '
                      '%d rows, cursor %d,%d' % (signon[3], signon[0], signon[1]))
                return 1
            if len(shown) < 2 or shown[-2][4] != signon[4]:
                print('FAIL: disk IPL: the sign-on panel should wait for the operator; the screen still changes')
                return 1
            if not msp or msp[-1] < 100000:
                print('FAIL: disk IPL: SSP should be running on the MSP; %s MSP instructions' % (msp[-1] if msp else 'no'))
                return 1
            print('ssp-install-5362: the disk IPL reaches the IPL sign-on panel (%d rows, cursor %d,%d), CSP %d, '
                  'MSP %d instructions' % (signon[3], signon[0], signon[1], csp[0], msp[-1]))
            accept('ipl')

        # 5. the first sign-on, SSP's main menu, and one harmless command.
        def signon_line(n):
            return 'send console tab\n' * n
        body = ('show console screen\ntype console OPER\n' + signon_line(4) +
                'type console 121687\ntype console 120000\nstep %d\nshow console screen\n' % (TYPE_FIELDS * 1000000) +
                'send console Enter\n' + wait(SIGNON_TO_MENU) +
                'type console STATUS\nstep %d\nshow console screen\n' % (TYPE_FIELDS * 1000000) +
                'send console Enter\n' + wait(COMMAND) +
                'show cpu\nsave snapshot "%s"\n' % point('session') +
                # The system has a printer (0.1), so SSP lists to the spool
                # file unless the session asks for the display.
                'type console SYSLIST CRT\nstep %d\n' % (TYPE_FIELDS * 1000000) +
                'send console Enter\n' + wait(COMMAND) +
                'type console CATALOG\nstep %d\nshow console screen\n' % (TYPE_FIELDS * 1000000) +
                'send console Enter\n' + wait(LISTING) +
                'send console Enter\n' + wait(COMMAND) +
                ('type console BLDLIBR %s,40\nstep %d\n' % (LIBRARY, TYPE_FIELDS * 1000000) +
                 'send console Enter\n' + wait(BUILD) + 'vtoc user\n') * 2)
        text = run_stage(sim, work, keep, 'session', ros, point('ipl'), body)
        shown = st.screens(text)
        csp = st.last_csp(text)
        menu_at = 2 + SIGNON_TO_MENU // CHUNK
        command_at = menu_at + 1 + COMMAND // CHUNK
        listing_at = command_at + COMMAND // CHUNK + 1 + LISTING // CHUNK
        back_at = listing_at + COMMAND // CHUNK
        built_at = back_at + BUILD // CHUNK
        refused_at = built_at + BUILD // CHUNK
        if csp is None or csp[2] != 'running' or len(shown) != refused_at:
            print('FAIL: session: the run stopped early; %d console screens, CSP %s' % (len(shown), csp))
            return 1
        before, typed, menu = shown[0], shown[1], shown[menu_at - 1]
        typed_menu, command = shown[menu_at], shown[command_at - 1]
        # The date and time fields filled to their last digit move the
        # cursor on to the next field (the time field's last digit asks the
        # station whether the field is full).
        if typed[0] <= before[0] + 2:
            print('FAIL: session: the sign-on fields should fill and move the cursor on; cursor %d,%d from %d,%d'
                  % (typed[0], typed[1], before[0], before[1]))
            return 1
        # Enter: SSP's IPL procedure runs and ends at the main menu, which
        # waits for a command with the cursor in its command field; every
        # key reached the controller.
        if menu[4] == typed[4] or shown[menu_at - 2][4] != menu[4] or menu[1] < 2:
            print('FAIL: session: Enter should lead to a menu that waits in a field; cursor %d,%d' % (menu[0], menu[1]))
            return 1
        if menu[2] <= typed[2]:
            print('FAIL: session: the sign-on keys should reach the controller; %d delivered' % menu[2])
            return 1
        # The command: its display replaces the menu and waits, ready for
        # the next command with the cursor in the menu's command field.
        if command[4] == typed_menu[4] or shown[command_at - 2][4] != command[4] or command[3] < 5:
            print('FAIL: session: the command should show its own display and wait')
            return 1
        if (command[0], command[1]) != (menu[0], menu[1]) or command[2] <= typed_menu[2]:
            print('FAIL: session: after the command the cursor should be back in the command field; cursor %d,%d, '
                  'menu %d,%d' % (command[0], command[1], menu[0], menu[1]))
            return 1
        # CATALOG: the listing is drawn on the station's 27 x 132 screen,
        # with text past column 80 and its prompt below row 24, and waits
        # there; Enter brings the menu back at 24 x 80, the cursor in its
        # command field.
        listing, back = shown[listing_at - 1], shown[back_at - 1]
        wide = [i + 1 for i, row in enumerate(listing[4]) if row[80:].strip()]
        if listing[5] != (27, 132) or len(listing[4]) != 27 or len(listing[4][0]) != 132:
            print('FAIL: session: CATALOG should list on a 27 x 132 screen; got %dx%d, %d rows drawn'
                  % (listing[5][0], listing[5][1], len(listing[4])))
            return 1
        if not wide or listing[0] <= 24 or shown[listing_at - 2][4] != listing[4]:
            print('FAIL: session: the listing should reach past column 80 (rows %s) and wait with the cursor below '
                  'row 24 (cursor %d,%d)' % (wide, listing[0], listing[1]))
            return 1
        # The heading rows hold nothing where another heading's pieces once
        # landed: the row after the title is blank past column 80, and the
        # row after that is blank up to its date on the right (columns 1-118).
        # Pieces read from the wrong sector of the message member broke both.
        titled = [i for i, row in enumerate(listing[4]) if i > 0 and row.strip()]
        title = titled[0] if titled else 0
        if title + 2 >= len(listing[4]) or listing[4][title + 1][80:].strip() or \
                listing[4][title + 2][:118].strip():
            print('FAIL: session: CATALOG\'s heading rows %d-%d should be blank past column 80 and before column 119'
                  % (title + 2, title + 3))
            return 1
        if back[5] != (24, 80) or len(back[4]) != 24 or (back[0], back[1]) != (menu[0], menu[1]):
            print('FAIL: session: Enter after the listing should bring back the 24 x 80 menu; %dx%d, cursor %d,%d'
                  % (back[5][0], back[5][1], back[0], back[1]))
            return 1
        print('ssp-install-5362: signed on to the main menu (cursor %d,%d), a command shown (%d rows), %d keys, CSP %d'
              % (menu[0], menu[1], command[3], command[2], csp[0]))
        print('ssp-install-5362: CATALOG lists on 27 x 132 (%d rows past column 80, cursor %d,%d) and Enter brings '
              'back the 24 x 80 menu' % (len(wide), listing[0], listing[1]))
        # BLDLIBR: the first builds the library, whose entry the disk's user
        # VTOC then holds, and the menu comes back to its command field; the
        # second of the same name is refused with a message and adds nothing.
        built, refused = shown[built_at - 1], shown[refused_at - 1]
        vtocs = user_vtocs(text)
        if len(vtocs) != 2:
            print('FAIL: session: BLDLIBR: expected two VTOC listings, got %d' % len(vtocs))
            return 1
        libraries = [e for e in vtocs[0][1] if e == (LIBRARY, 'Library')]
        if len(libraries) != 1 or (built[0], built[1]) != (menu[0], menu[1]):
            print('FAIL: session: BLDLIBR %s should add its library to the user VTOC and come back to the menu; '
                  'VTOC %s, cursor %d,%d' % (LIBRARY, vtocs[0][1], built[0], built[1]))
            return 1
        if message_id(refused[4]) != EXISTS or vtocs[1] != vtocs[0]:
            print('FAIL: session: a second BLDLIBR %s should be refused (%s) and leave the VTOC as it was; '
                  'message %s, VTOC %s' % (LIBRARY, EXISTS, message_id(refused[4]), vtocs[1][1]))
            return 1
        print('ssp-install-5362: BLDLIBR %s adds it to the user VTOC (%d entries), and a second is refused (%s)'
              % (LIBRARY, vtocs[0][0], EXISTS))
        if line:
            print('ssp-install-5362: all of it with the communications line card')
            return 0
        # 6. the same sign-on at a terminal on a TWX1 cable.
        terminal = os.environ.get('SIM36_TWX1_TERMINAL', '')
        if not terminal:
            print('ssp-install-5362: twx1 stage left out: no SIM36_TWX1_TERMINAL')
        else:
            result = twx1_session(sim, os.path.abspath(terminal), work, ros, point('ipl'))
            wrong = twx1_failure(result, menu)
            if wrong:
                print('FAIL: twx1: ' + wrong)
                print('\n'.join(result[2].splitlines()[-15:]))
                return 1
            print('ssp-install-5362: a terminal on a TWX1 cable survives an unplug and signs on to the main menu')

        # 7. diskettes formatted, saved to, ejected and read back.
        # One at a time where the runs share the host's ports.
        parallel = 1 if os.environ.get('SIM36_TEST_PORTS_ISOLATED') == 'lock' else len(FORMATS)
        with concurrent.futures.ThreadPoolExecutor(parallel) as pool:
            runs = [pool.submit(diskette_stage, sim, work, keep, ros, point('session'), *f) for f in FORMATS]
            wrong = [w for r in runs for w in r.result()]
        for w in wrong:
            print('FAIL: diskettes: ' + w)
        if wrong:
            return 1
        print('ssp-install-5362: INIT %s format a diskette, and a library saved to it comes back after an eject'
              % ' and '.join(f[0] for f in FORMATS))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
