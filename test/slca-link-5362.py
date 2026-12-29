#!/usr/bin/env python3
"""SSP on the microcode 5362 talks to a snusnu partner over its
communications line card, as the primary and as the secondary station.

A System/36 IPLs from a disk image (on an overlay) and signs on once; both
roles start from that checkpoint, against a local QA concentrator:

  primary    ENABLE calls the concentrator's PING service: XID, SNRM and UA,
             and STRTGRP moves I-frames both ways, none of them repeated.
             A checkpoint loaded with the line open has no call; SSP reports
             the line (SYS-8450) and its option 0 calls the partner again.
             The same after the concentrator restarts.  DISABLE disconnects
             and closes the line.
  secondary  ENABLE listens; sim36_snusnu_probe calls, I-frames go both ways,
             and after the hang-up a second call gets through.  DISABLE
             closes the line.

SIM/36's own trace lines are checked and nothing else, except for the message
number on the console.  Guest screens are never printed.

Environment:
    SIM36_SLCA_DISK         a 30 MB 5362 disk image, IBM's and never part of
                            the repository: SSP 5.1 installed with the card
                            fitted (test/ssp-install-5362.py --line) and its
                            communications feature, with two CNFIGICF pairs on
                            line 1.  APPCSUBS in #CNFGLIB is an APPC subsystem
                            on a primary line, with the location PING;
                            SECSUBS in COMMSLIB is one on a secondary line,
                            for the remote node 05D/05D02
    SIM36_FIRMWARE_5362     the 5362 ROS (or SIM36_FIRMWARE_MEDIA)
    SNUSNU_QA_CONCENTRATOR  a QA concentrator built from snusnu
    SIM36, SIM36_SNUSNU_PROBE  the executables under test

Without any of them the gate is skipped (77).  The concentrator listens on a
loopback port inside the gate's network namespace (ctest: BINDS_PORTS).  The
tokens are published QA fixture values, passed through files.
"""
import importlib.util
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location('selftest5362', os.path.join(HERE, 'selftest-5362.py'))
st = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(st)

SKIP = 77
TOKEN = 'qa-%s-router-token-1234567890'
I_OUT = r'guest -> station [0-9A-F]{2}: I N'
I_IN = r'-> guest I N'
REPEATED = r'guest missed \d+ I-frame'

passed = failed = 0


def check(name, ok):
    global passed, failed
    print('  %-68s %s' % (name, 'PASS' if ok else 'FAIL'), flush=True)
    passed, failed = passed + bool(ok), failed + (not ok)
    return ok


def free_port():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


class Concentrator:
    def __init__(self, program, work):
        self.program, self.work, self.port, self.proc = program, work, free_port(), None
        self.url = 'ws://127.0.0.1:%d/router/v1/ws' % self.port

    def start(self):
        with open(os.path.join(self.work, 'qa.log'), 'a') as log:
            self.proc = subprocess.Popen(
                [self.program, '-listen', '127.0.0.1:%d' % self.port, '-origin', 'http://localhost:%d' % self.port],
                cwd=self.work, stdout=log, stderr=subprocess.STDOUT, env=dict(os.environ, TMPDIR=self.work))
        for _ in range(600):
            if self.proc.poll() is not None:
                break
            try:
                socket.create_connection(('127.0.0.1', self.port), 0.5).close()
                return
            except OSError:
                time.sleep(0.1)
        raise SystemExit('FAIL: the QA concentrator does not listen')

    def stop(self):
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.proc = None


class Guest:
    """One sim36 driven through its monitor, a command at a time."""

    def __init__(self, sim, work, ros, setup):
        self.proc = subprocess.Popen([sim], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     universal_newlines=True, errors='replace', cwd=work,
                                     env=dict(os.environ, TMPDIR=work))
        self.text, self.count = '', 0
        for line in ['set terminal multiplex off', 'set firmware 5362 "%s"' % ros, st.panel_line().strip()] + setup:
            self.cmd(line)

    def cmd(self, line):
        """The command's output.  An unknown word after it marks its end."""
        self.count += 1
        mark = 'end-of-%d' % self.count
        self.proc.stdin.write(line + '\n' + mark + '\n')
        self.proc.stdin.flush()
        out = ''
        while True:
            got = self.proc.stdout.readline()
            if not got:
                raise SystemExit('FAIL: sim36 ended at: ' + line)
            if mark in got:
                self.text += out
                return out
            out += got

    def run(self, seconds):
        self.cmd('start')
        self.cmd('wait %d' % seconds)
        self.cmd('stop')

    def rows(self):
        shown = st.screens(self.cmd('show console screen'))
        return shown[-1][4] if shown else []

    def until(self, pattern, seconds, mark):
        """Run until a trace line after `mark` matches."""
        for _ in range(0, seconds, 2):
            if re.search(pattern, self.text[mark:]):
                return True
            self.run(2)
        return re.search(pattern, self.text[mark:]) is not None

    def settle(self, millions=300):
        last = None
        for _ in range(0, millions, 10):
            self.cmd('step 10000000')
            rows = self.rows()
            if rows == last:
                return
            last = rows

    def command(self, text, seconds):
        self.cmd('type console ' + text)
        self.run(2)
        self.cmd('send console Enter')
        self.run(seconds)

    def switch(self):
        """To the console display, or back to the command display."""
        self.cmd('send console sysreq')
        self.run(1)
        self.cmd('send console Enter')
        self.run(2)

    def reply(self, message, option, seconds=120):
        """Wait for a message on the system console and answer it.  The
        console display shows what is there when it is entered, so it is
        entered again for each look."""
        for _ in range(0, seconds, 12):
            self.run(6)
            self.switch()
            found = [m.group(1) for m in (re.match(r'\s*(\d\d)\s+' + message, r) for r in self.rows()) if m]
            if found:
                self.command('%s,%d' % (found[-1], option), 2)
            self.switch()
            if found:
                return True
        return False

    def close(self):
        if self.proc.poll() is None:
            try:
                self.proc.communicate('quit\n', timeout=60)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()


def sign_on(sim, work, ros, disk, checkpoint):
    g = Guest(sim, work, ros, [
        'set machine model 5362', 'set machine csp-type microcode', 'set machine csp-attachments slca-e',
        'set machine storage 1M', 'attach disk0 "%s" overlay' % disk, 'set panel function 1', 'set panel data 0000',
        'ipl pause'])
    try:
        # The sign-on panel is the first screen with rows and an input field
        # that stays as it is.
        last = None
        for _ in range(150):
            g.cmd('step 10000000')
            shown = st.screens(g.cmd('show console screen'))
            now = shown[-1] if shown else None
            if now and now[3] >= 5 and now[0] >= 4 and now[1] >= 2 and last and last[4] == now[4]:
                break
            last = now
        else:
            return False
        g.cmd('type console OPER')
        for _ in range(4):
            g.cmd('send console tab')
        g.cmd('type console 121687')
        g.cmd('type console 120000')
        g.cmd('step 10000000')
        for _ in range(2):
            g.cmd('send console Enter')
            g.settle()
            g.settle()
        return 'saved' in g.cmd('save snapshot "%s"' % checkpoint)
    finally:
        g.close()


def linked(sim, work, ros, qa, who, names, checkpoint):
    token = os.path.join(work, who + '.token')
    with open(os.open(token, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), 'w') as f:
        f.write(TOKEN % who + '\n')
    g = Guest(sim, work, ros, ['set line1 snusnu ' + qa.url, 'set line1 snusnu-token file:' + token] + names +
              ['load snapshot "%s"' % checkpoint, 'trace comm'])
    return g, token


def primary(sim, work, ros, qa, checkpoint):
    print('== primary', flush=True)
    g, _token = linked(sim, work, ros, qa, 'alice',
                       ['set line1 snusnu-cp QAALICE.SIM36', 'set line1 snusnu-partner SNUSNU.PING'], checkpoint)
    contact = r'(?s)call connected to SNUSNU\.PING.*-> guest XID.*: SNRM.*-> guest UA'
    try:
        g.command('ENABLE APPCSUBS,#CNFGLIB,1', 4)
        check('ENABLE: the guest is the primary; XID, SNRM and UA', g.until(contact, 40, 0) and
              'it is the primary station' in g.text)
        mark = len(g.text)
        g.command('STRTGRP PING', 10)
        check('STRTGRP: I-frames both ways', re.search(I_OUT, g.text[mark:]) and re.search(I_IN, g.text[mark:]))
        check('no I-frame is sent twice', not re.search(REPEATED, g.text))

        inside = os.path.join(work, 'linked.s36')
        g.cmd('save snapshot "%s"' % inside)
        mark = len(g.text)
        g.cmd('load snapshot "%s"' % inside)
        g.cmd('trace comm')
        check('a loaded checkpoint keeps the line open and drops the call',
              'a call is not resumed' in g.text[mark:] and g.until('link: line-ready', 20, mark))
        check('SSP reports the line; option 0', g.reply('SYS-8450', 0))
        check('the partner is called again', g.until(contact, 40, mark))

        mark = len(g.text)
        qa.stop()
        check('the concentrator goes: the link is down', g.until('line1: link down', 30, mark))
        qa.start()
        check('it comes back: the link is up again', g.until('line1: link up', 60, mark))
        check('SSP reports the line; option 0', g.reply('SYS-8450', 0))
        check('the partner is called again', g.until(contact, 40, mark))

        mark = len(g.text)
        g.command('DISABLE APPCSUBS', 6)
        check('DISABLE: DISC, and the line closes',
              g.until('line closed by the system', 30, mark) and re.search(': DISC', g.text[mark:]))
        check('the token never appears', TOKEN % 'alice' not in g.text)
        return g.text
    finally:
        g.close()


def secondary(sim, work, ros, qa, checkpoint, probe):
    print('== secondary', flush=True)
    g, _token = linked(sim, work, ros, qa, 'bob', ['set line1 snusnu-cp QABOB.S36'], checkpoint)
    token = os.path.join(work, 'caller.token')
    with open(os.open(token, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), 'w') as f:
        f.write(TOKEN % 'alice' + '\n')
    try:
        g.command('ENABLE SECSUBS,COMMSLIB,1', 4)
        check('ENABLE: the line opens and nothing is sent',
              g.until('line1: link up', 30, 0) and not re.search(r'guest -> station', g.text))
        for call in ('a call', 'a second call'):
            mark = len(g.text)
            with open(os.path.join(work, 'probe.log'), 'a') as log:
                caller = subprocess.Popen([probe, '--url', qa.url, '--token', 'file:' + token, '--cp', 'QAALICE.REMSYS',
                                           '--node', '05D05D02', '--partner', 'QABOB.S36'], stdout=log,
                                          stderr=subprocess.STDOUT)
            try:
                check(call + ': XID, SNRM and UA', g.until(r'(?s)-> guest XID.*-> guest SNRM.*: UA', 40, mark))
                # The probe is no APPC partner, so SSP refuses its session;
                # that takes I-frames both ways.
                check(call + ': I-frames both ways',
                      g.until(I_IN, 30, mark) and g.until(I_OUT, 30, mark))
            finally:
                if caller.poll() is None:
                    caller.terminate()
                caller.wait()
            check(call + ' ends', g.until('line1: call (lost|ended)', 30, mark))
            g.run(4)
        check('the guest is the secondary', 'it is the secondary' in g.text)
        mark = len(g.text)
        g.command('DISABLE SECSUBS', 6)
        check('DISABLE: the line closes', g.until('line closed by the system', 40, mark))
        check('the token never appears', TOKEN % 'bob' not in g.text)
        return g.text
    finally:
        g.close()


def main():
    sim = os.path.abspath(os.environ.get('SIM36', os.path.join('build', 'linux', 'sim36')))
    probe = os.path.abspath(os.environ.get('SIM36_SNUSNU_PROBE', os.path.join('build', 'linux', 'sim36_snusnu_probe')))
    disk, program = os.environ.get('SIM36_SLCA_DISK', ''), os.environ.get('SNUSNU_QA_CONCENTRATOR', '')
    ros = st.find_ros()
    if ros is None or not all(os.path.isfile(p) for p in (disk, program, sim, probe)):
        print('skipped: set SIM36_SLCA_DISK, SNUSNU_QA_CONCENTRATOR and SIM36_FIRMWARE_5362 '
              '(docs/hardware-csp.md, section 18.12)')
        return SKIP
    work = tempfile.mkdtemp(prefix='sim36-slca-link-')
    qa = Concentrator(os.path.abspath(program), work)
    try:
        qa.start()
        checkpoint = os.path.join(work, 'signed-on.s36')
        if not check('the disk IPLs and OPER signs on', sign_on(sim, work, os.path.abspath(ros), os.path.abspath(disk),
                                                                checkpoint)):
            return 1
        for role in (lambda: primary(sim, work, os.path.abspath(ros), qa, checkpoint),
                     lambda: secondary(sim, work, os.path.abspath(ros), qa, checkpoint, probe)):
            before = failed
            text = role()
            if failed != before:
                print('-- SIM/36 trace, last lines')
                print('\n'.join([l for l in text.splitlines() if re.match(r'comm |line1:', l)
                                 and 'line card: frame' not in l and ' RR ' not in l][-60:]))
    finally:
        qa.stop()
        shutil.rmtree(work, ignore_errors=True)
    print('%d passed, %d failed' % (passed, failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
