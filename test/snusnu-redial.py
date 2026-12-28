#!/usr/bin/env python3
"""An SDLC line over snusnu survives its concentrator, as a leased line
survives a modem drop.

Two System/36 guests from SIM36_COMMS_VOLUME (each on its own overlay) are
set up as test/snusnu-s36-pair.sh sets them up: A is the SDLC primary, router
QAALICE, calling B (QABOB.LOCLOC), the secondary.  Then:

  1. A enables while the QA concentrator is not running.  Its XID goes
     nowhere; the IOP's retries run out on a dead line, the line is
     inoperative (81), SSP says SYS-8457 "Connection failure" and keeps
     APPCSUBS enabled (no SYS-5649).
  2. The concentrator starts, B enables, and the operator answers 0 on A:
     SSP enables the line again, its XID places the call, and STRTGRP brings
     the session group up with an active session.
  3. The concentrator is killed.  Neither guest sees a DISC or an RD: the
     stations hear nothing more, and after the primary's retries and the
     secondary's inactivity timer both lines are inoperative, SYS-8457 on
     each, the subsystems still enabled.  The concentrator restarts; 0 on B
     and then on A brings the call, the group and a session back.
  4. A long outage: the concentrator is killed again and A's operator
     retries while it is still down.  The retry's XIDs go nowhere, and SSP
     answers with SYS-8457 again, never SYS-5649.  Restarted, a final retry
     recovers the line and the group once more.

Guest screens are never printed: every check reads the monitor transcript,
and a failure shows only SIM/36's own trace lines (comm, snusnu), never a
console line, since the licensed volume may be attached.

SIM36_COMMS_VOLUME      a volume whose #CNFGLIB holds APPCLINE and APPCSUBS,
                        as test/comm-enable.sh describes; unset -> skipped
SNUSNU_QA_CONCENTRATOR  a QA concentrator built from snusnu; unset (and no
                        Go with a snusnu checkout in SNUSNU_DIR) -> skipped
SIM36                   the sim36 executable

The concentrator listens on a loopback port inside the gate's own network
namespace (ctest: BINDS_PORTS).  The two tokens are published QA fixture
values (snusnu concentrator/QA.md), passed through files.
"""
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import sim36env  # noqa: E402

VOLUME = os.environ.get("SIM36_COMMS_VOLUME", "")
if not VOLUME:
    print("SKIP: no communications volume (set SIM36_COMMS_VOLUME)")
    sys.exit(77)
if not os.path.isfile(sim36env.exe()):
    print("SKIP: no sim36 executable at %s (set SIM36)" % sim36env.exe())
    sys.exit(77)

TMP = tempfile.mkdtemp(prefix="sim36-redial-")
QA = os.environ.get("SNUSNU_QA_CONCENTRATOR", "")
if QA:
    if not os.access(QA, os.X_OK):
        print("FAIL: SNUSNU_QA_CONCENTRATOR (%s) is not an executable" % QA)
        sys.exit(1)
else:
    snusnu = os.environ.get("SNUSNU_DIR", os.path.join(ROOT, "..", "snusnu"))
    source = os.path.join(snusnu, "concentrator")
    if not shutil.which("go") or not os.path.isdir(os.path.join(source, "cmd", "snusnu-concentrator-qa")):
        print("SKIP: no QA concentrator (set SNUSNU_QA_CONCENTRATOR, or SNUSNU_DIR with Go installed)")
        sys.exit(77)
    QA = os.path.join(TMP, "qa")
    built = subprocess.run(["go", "build", "-o", QA, "./cmd/snusnu-concentrator-qa"], cwd=source,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    if built.returncode != 0:
        print(built.stdout)
        print("SKIP: the QA concentrator does not build here")
        sys.exit(77)

TOKEN = re.compile(r"qa-(alice|bob)-router-token")
t0 = time.time()


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


PORT = free_port()


class Concentrator(object):
    def __init__(self):
        self.proc = None
        self.log = os.path.join(TMP, "qa.log")
        self.data = os.path.join(TMP, "qa-data")
        os.makedirs(self.data, exist_ok=True)

    def start(self):
        with open(self.log, "a") as log:
            self.proc = subprocess.Popen([QA, "-listen", "127.0.0.1:%d" % PORT, "-origin",
                                          "http://localhost:%d" % PORT], cwd=self.data, stdout=log,
                                         stderr=subprocess.STDOUT, env=dict(os.environ, TMPDIR=self.data))
        deadline = time.time() + 60
        while time.time() < deadline:
            if self.proc.poll() is not None:
                break
            try:
                socket.create_connection(("127.0.0.1", PORT), 0.5).close()
                return
            except OSError:
                time.sleep(0.1)
        with open(self.log) as f:
            print(f.read())
        raise SystemExit("FAIL: the QA concentrator does not listen on 127.0.0.1:%d" % PORT)

    def stop(self):
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.proc = None


class Guest(object):
    """One sim36 driven through its monitor on stdin."""

    def __init__(self, name, router, cp, partner=None):
        self.name = name
        token = os.path.join(TMP, name + ".token")
        with open(token, "w") as f:
            f.write("qa-%s-router-token-1234567890\n" % router)
        os.chmod(token, 0o600)
        lines = ["do %s" % sim36env.monitor_path(os.path.join(HERE, "advanced36-nolisten.sim")),
                 "set machine ipl-type attend",
                 "attach disk0 %s overlay" % sim36env.monitor_path(VOLUME),
                 "set line1 snusnu ws://127.0.0.1:%d/router/v1/ws" % PORT,
                 "set line1 snusnu-token file:%s" % sim36env.monitor_path(token),
                 "set line1 snusnu-cp %s" % cp]
        if partner:
            lines.append("set line1 snusnu-partner %s" % partner)
        config = os.path.join(TMP, name + ".sim")
        with open(config, "w") as f:
            f.write("\n".join(lines) + "\n")
        folder = os.path.join(TMP, name)
        os.makedirs(folder)
        env = dict(os.environ, TMPDIR=folder, TMP=folder, TEMP=folder)
        self.proc = subprocess.Popen([sim36env.exe(), "-c", config], cwd=ROOT, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True,
                                     bufsize=1, env=env)
        self.lines = []
        self.changed = threading.Condition()
        threading.Thread(target=self._collect, daemon=True).start()

    def _collect(self):
        for line in self.proc.stdout:
            with self.changed:
                self.lines.append(line)
                self.changed.notify_all()

    def cmd(self, line):
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()

    def mark(self):
        with self.changed:
            return len(self.lines)

    def since(self, mark):
        with self.changed:
            return "".join(self.lines[mark:])

    def wait_for(self, pattern, timeout, after=0):
        """The first transcript line after `after` that matches, or None."""
        rx = re.compile(pattern)
        deadline = time.time() + timeout
        with self.changed:
            while True:
                for line in self.lines[after:]:
                    if rx.search(line):
                        return line
                left = deadline - time.time()
                if left <= 0 or self.proc.poll() is not None:
                    return None
                self.changed.wait(min(left, 0.25))

    def idle(self, seconds=120):
        mark = self.mark()
        self.cmd("wait idle %d" % seconds)
        self.wait_for(r"wait: ", seconds + 30, mark)

    def pause(self, seconds):
        mark = self.mark()
        self.cmd("wait %d" % seconds)
        self.wait_for(r"wait: ", seconds + 30, mark)

    def screen(self, puts=(), key="Enter"):
        self.cmd("clear console")
        for row, col, text in puts:
            self.cmd("put console %d %d %s" % (row, col, text))
        self.cmd("send console " + key)
        self.idle()

    def command(self, text):
        self.screen([(22, 3, text)])

    def sign_on_and_edit_line(self):
        self.cmd("ipl")
        self.idle()
        self.screen([(6, 56, "QSECOFR"), (16, 56, "010196"), (17, 56, "120000")])
        self.cmd("send console Enter")
        self.idle()
        self.command("CNFIGICF")
        self.screen([(4, 67, "APPCLINE"), (6, 67, "#CNFGLIB"), (14, 67, "2")])
        self.screen()
        self.screen()

    def subsystem_text(self):
        """STATUS SUBSYS: the transcript of the command's display."""
        mark = self.mark()
        self.command("STATUS SUBSYS")
        return self.since(mark)

    def group_text(self):
        mark = self.mark()
        self.command("STATUS APPC,LOCLOC")
        return self.since(mark)

    def reply(self, message, option):
        """Answer `message` (SYS-nnnn) on the Console display with `option`.
        False when the message is not there."""
        mark = self.mark()
        self.cmd("send console sysreq")
        self.idle()
        self.screen()
        text = self.since(mark)
        ids = {}
        reply_id = None
        for m in re.finditer(r"console: PUT (\d+),(\d+) '([^']*)'", text):
            row, col, value = int(m.group(1)), int(m.group(2)), m.group(3)
            if col == 2 and re.match(r"^\d\d$", value.strip()):
                ids[row] = value.strip()
            elif col == 6 and value.startswith(message) and row in ids:
                reply_id = ids[row]
        if reply_id is None:
            self.cmd("send console sysreq")
            self.idle()
            self.screen()
            return False
        self.screen([(23, 6, "%s,%s" % (reply_id, option))])
        # Back to the command display.
        self.cmd("send console sysreq")
        self.idle()
        self.screen()
        return True

    def quit(self):
        if self.proc.poll() is None:
            try:
                self.cmd("trace off")
                self.cmd("quit")
                self.proc.wait(timeout=60)
            except (OSError, subprocess.TimeoutExpired):
                self.proc.kill()
                self.proc.wait()


passed = failed = 0
guests = []


def check(name, ok):
    global passed, failed
    print("  %-66s %s" % (name, "PASS" if ok else "FAIL"), flush=True)
    if ok:
        passed += 1
    else:
        failed += 1
    return ok


def emulator_lines(guest, n=60):
    """SIM/36's own trace lines (never a console line: guest screens stay
    out of the log)."""
    with guest.changed:
        keep = [line for line in guest.lines
                if ("comm " in line or "snusnu " in line or "line1" in line) and "console" not in line
                and not TOKEN.search(line)]
    return "".join(keep[-n:])


def subsystem_enabled(guest):
    text = guest.subsystem_text()
    return "'Enabled" in text and "SYS-5649" not in text


def group_with_session(guest):
    """STATUS APPC,LOCLOC shows the group started with an active session."""
    text = guest.group_text()
    return "PUT 7,11 'Started" in text and re.search(r"PUT 7,64 '0*[1-9]", text) is not None


def recover(a, b, label, b_failed=True):
    """0 on B's and then A's SYS-8457 (each reply checks that the message is
    there); the call, the group and a session come back."""
    if b_failed:
        check("%s: B's operator retries (SYS-8457 option 0)" % label, b.reply("SYS-8457", 0))
        b.pause(3)
    mark = a.mark()
    check("%s: A's operator retries (SYS-8457 option 0)" % label, a.reply("SYS-8457", 0))
    check("%s: SSP enables A's line again" % label,
          a.wait_for(r"enabled as primary station", 30, mark) is not None)
    check("%s: A's XID places the call again" % label,
          a.wait_for(r"XID answered", 60, mark) is not None)
    check("%s: the station is contacted again" % label,
          a.wait_for(r"SNRM answered", 60, mark) is not None)
    a.pause(5)
    a.command("STRTGRP LOCLOC")
    a.pause(15)
    check("%s: the session group is started with an active session" % label, group_with_session(a))
    check("%s: A's subsystem is enabled" % label, subsystem_enabled(a))
    check("%s: B's subsystem is enabled" % label, subsystem_enabled(b))


qa = Concentrator()
try:
    b = Guest("b", "bob", "QABOB.LOCLOC")
    a = Guest("a", "alice", "QAALICE.RMTLOC", "QABOB.LOCLOC")
    guests = [a, b]

    def setup_b():
        # REMSYS's block ID becomes 03E (snusnu-s36-pair.sh says why).
        b.sign_on_and_edit_line()
        b.screen()
        b.screen([(11, 4, "2")])
        b.screen([(9, 67, "03E")])
        b.screen(key="F7")
        b.screen(key="F7")

    def setup_a():
        # Primary, station XID 05D02; REMSYS at 01 with XID 05D01; APPCSUBS:
        # local location RMTLOC, remote location LOCLOC on REMSYS.
        a.sign_on_and_edit_line()
        a.screen([(3, 67, "1"), (17, 67, "05D02")])
        a.screen()
        a.screen([(6, 67, "1"), (7, 67, "REMSYS")])
        a.screen([(7, 67, "01"), (11, 67, "05D01")])
        a.screen(key="F7")
        a.screen()
        a.screen([(4, 67, "APPCSUBS"), (6, 67, "#CNFGLIB"), (14, 67, "2")])
        a.screen()
        a.screen()
        a.screen()
        a.screen([(4, 67, "RMTLOC")])
        a.screen([(6, 67, "1"), (7, 67, "LOCLOC"), (8, 67, "REMSYS")])
        a.screen(key="F7")
        a.screen(key="F7")

    helper = threading.Thread(target=setup_b)
    helper.start()
    setup_a()
    helper.join()
    for g in guests:
        g.cmd("trace comm snusnu")

    print("== 1. ENABLE with the concentrator unreachable", flush=True)
    mark = a.mark()
    a.command("ENABLE APPCSUBS,#CNFGLIB,1")
    check("the line opens over snusnu", a.wait_for(r"carried by line1 snusnu", 30, mark) is not None)
    check("the link cannot connect", a.wait_for(r"cannot connect", 30, mark) is not None)
    check("A's XID goes nowhere; the IOP retries it",
          a.wait_for(r"XID not delivered; the IOP sends it again", 30, mark) is not None)
    check("the retries end on a dead line: line inoperative (81)",
          a.wait_for(r"no XID delivered: the link to the concentrator is down", 60, mark) is not None)
    shown = a.mark()
    a.cmd("show console")
    check("SSP posts a message for the operator",
          a.wait_for(r"message waiting indicator is ON", 10, shown) is not None)
    check("no DLC open failure or detach", "terminate and detach" not in a.since(mark))
    check("A's subsystem stays enabled", subsystem_enabled(a))

    print("== 2. the concentrator comes up; the operator retries", flush=True)
    qa.start()
    mark_b = b.mark()
    b.command("ENABLE APPCSUBS,#CNFGLIB,1")
    check("B's link comes up", b.wait_for(r"line1: link up", 30, mark_b) is not None)
    check("A's link comes up by itself", a.wait_for(r"line1: link up", 60, mark) is not None)
    recover(a, b, "retry after ENABLE", b_failed=False)

    print("== 3. the concentrator restarts", flush=True)
    mark, mark_b = a.mark(), b.mark()
    qa.stop()
    for g, m, who in ((a, mark, "A"), (b, mark_b, "B")):
        check("%s: the call is lost, not ended" % who, g.wait_for(r"line1: call lost", 30, m) is not None)
    # Past the primary's retries (24 s) and the secondary's inactivity
    # timer (30 s), many poll cycles.
    for g, m, who, wait in ((a, mark, "A", 40), (b, mark_b, "B", 45)):
        check("%s: the line is inoperative (81) after its timers" % who,
              g.wait_for(r"the line or modem is gone", wait, m) is not None and
              g.wait_for(r"status \+39=81", 5, m) is not None)
        text = g.since(m)
        check("%s: no RD or DISC reached SSP" % who,
              "status +39=14" not in text and "status +39=15" not in text)
        check("%s: SSP keeps the line allocated (no detach)" % who, "terminate and detach" not in text)
    check("A: the subsystem stays enabled (no SYS-5649)", subsystem_enabled(a))
    check("B: the subsystem stays enabled (no SYS-5649)", subsystem_enabled(b))
    qa.start()
    check("A's link reconnects by itself", a.wait_for(r"line1: link up", 60, mark) is not None)
    check("B's link reconnects by itself", b.wait_for(r"line1: link up", 60, mark_b) is not None)
    recover(a, b, "after the restart")

    print("== 4. a long outage", flush=True)
    mark, mark_b = a.mark(), b.mark()
    qa.stop()
    check("A: the line is inoperative (81) after its retries",
          a.wait_for(r"the line or modem is gone", 40, mark) is not None)
    check("B: the line is inoperative (81) after its inactivity timer",
          b.wait_for(r"the line or modem is gone", 45, mark_b) is not None)
    # The operator retries while the concentrator is still down.
    retry = a.mark()
    check("A's operator retries during the outage", a.reply("SYS-8457", 0))
    check("the retry's XIDs go nowhere: line inoperative (81) again",
          a.wait_for(r"no XID delivered: the link to the concentrator is down", 60, retry) is not None)
    text = a.since(mark)
    check("SSP never detaches the line", "terminate and detach" not in text)
    check("A: the subsystem is still enabled (no SYS-5649)", subsystem_enabled(a))
    qa.start()
    check("A's link reconnects by itself", a.wait_for(r"line1: link up", 60, retry) is not None)
    recover(a, b, "after the long outage")

    for g in guests:
        with g.changed:
            leaked = any(TOKEN.search(line) for line in g.lines)
        check("%s: the router token never appears" % g.name.upper(), not leaked)
finally:
    if failed:
        for g in guests:
            print("-- guest %s: SIM/36 trace (last lines)" % g.name.upper())
            print(emulator_lines(g))
    for g in guests:
        g.quit()
    qa.stop()
    shutil.rmtree(TMP, ignore_errors=True)

print("%d passed, %d failed" % (passed, failed))
sys.exit(0 if failed == 0 and passed > 0 else 1)
