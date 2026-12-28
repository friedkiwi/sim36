#!/usr/bin/env python3
"""A partner that ends an SDLC call on purpose does not make SSP give up
its line.

OS/400 drops a switched or LAN connection when the last session on it ends
(SWTDSC(*YES)) and still accepts the next call.  To the System/36 that is an
orderly disconnect: an RD to a primary.  V4R4's SDLC station state machine
keeps the station waiting for the guest's disconnect, which is then
good at once and frees the station, and the next open station is good.  SSP
7.5 then opens the station again and sends its XID: it calls the partner
back at once.

One guest from SIM36_COMMS_VOLUME (an overlay), set up as the primary of
test/snusnu-s36-pair.sh (router QAALICE, calling QABOB.LOCLOC), and
sim36_snusnu_partner as QABOB.LOCLOC: a scripted secondary that answers
XIDs and contact, and hangs up when told.

  1. ENABLE: the call is placed and the station contacted.
  2. The partner hangs up, twice: each time the guest gets RD, its
     disconnect and open station are good (never 42 or 23), its XID calls
     the partner back, the station is contacted again, the line is never
     detached and the subsystem stays enabled.
  3. The partner hangs up and stops answering: the guest's disconnect and
     open station are still good, its XID gets no answer (21 after the
     IOP's retries), and SSP ends the line, as on a leased line whose
     partner is down.

Guest screens are never printed: checks read the monitor transcript, and a
failure shows only SIM/36's own trace lines (comm, snusnu).

SIM36_COMMS_VOLUME      as test/snusnu-redial.py; unset -> skipped
SNUSNU_QA_CONCENTRATOR  as test/snusnu-redial.py; unset -> skipped
SIM36                   the sim36 executable
SIM36_SNUSNU_PARTNER    sim36_snusnu_partner (default: beside SIM36)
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

TMP = tempfile.mkdtemp(prefix="sim36-partner-close-")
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

PARTNER = os.environ.get("SIM36_SNUSNU_PARTNER",
                         os.path.join(os.path.dirname(sim36env.exe()), "sim36_snusnu_partner"))
if not os.access(PARTNER, os.X_OK):
    print("SKIP: no scripted partner at %s (set SIM36_SNUSNU_PARTNER)" % PARTNER)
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



class Partner(object):
    """sim36_snusnu_partner as QABOB.LOCLOC, with block 03E and ID 05D01
    (what A's REMSYS expects)."""

    def __init__(self):
        token = os.path.join(TMP, "partner.token")
        with open(token, "w") as f:
            f.write("qa-bob-router-token-1234567890\n")
        os.chmod(token, 0o600)
        self.proc = subprocess.Popen([PARTNER, "--url", "ws://127.0.0.1:%d/router/v1/ws" % PORT, "--token",
                                      "file:" + token, "--cp", "QABOB.LOCLOC", "--node", "03E05D01"],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     universal_newlines=True, bufsize=1)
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

    def wait_for(self, text, timeout, after=0):
        deadline = time.time() + timeout
        with self.changed:
            while True:
                if any(line.startswith("partner: " + text) for line in self.lines[after:]):
                    return True
                left = deadline - time.time()
                if left <= 0 or self.proc.poll() is not None:
                    return False
                self.changed.wait(min(left, 0.25))

    def quit(self):
        if self.proc.poll() is None:
            try:
                self.cmd("quit")
                self.proc.wait(timeout=20)
            except (OSError, subprocess.TimeoutExpired):
                self.proc.kill()
                self.proc.wait()


def hang_up(a, partner, label, answers):
    mark, pmark = a.mark(), partner.mark()
    if not answers:
        partner.cmd("ignore")
    partner.cmd("hangup")
    check("%s: the partner hangs up" % label, partner.wait_for("hung up", 10, pmark))
    check("%s: the guest gets RD (14)" % label, a.wait_for(r"status \+39=14", 30, mark) is not None)
    check("%s: its disconnect is good at once (not 42)" % label,
          a.wait_for(r"station disconnected after the call ended", 60, mark) is not None)
    check("%s: its open station is good (not 23)" % label,
          a.wait_for(r"station [0-9A-F]{2} opened", 60, mark) is not None)
    check("%s: its XID calls the partner back" % label,
          a.wait_for(r"IS op \+38=04 \(send XID\)", 60, mark) is not None)
    return mark


qa = Concentrator()
partner = None
try:
    qa.start()
    partner = Partner()
    check("the scripted partner is on the concentrator", partner.wait_for("ready", 60))
    a = Guest("a", "alice", "QAALICE.RMTLOC", "QABOB.LOCLOC")
    guests = [a]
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
    a.cmd("trace comm snusnu")

    print("== 1. ENABLE: the call is placed", flush=True)
    mark, pmark = a.mark(), partner.mark()
    a.command("ENABLE APPCSUBS,#CNFGLIB,1")
    check("the partner answers the XID", partner.wait_for("xid", 60, pmark))
    check("the guest's XID is answered", a.wait_for(r"XID answered", 60, mark) is not None)
    check("the station is contacted", a.wait_for(r"SNRM answered", 60, mark) is not None)
    check("the partner sees the contact", partner.wait_for("contacted", 30, pmark))
    a.pause(5)

    for n in (1, 2):
        label = "hang-up %d" % n
        pmark = partner.mark()
        mark = hang_up(a, partner, label, True)
        check("%s: the partner answers the new call" % label, partner.wait_for("contacted", 60, pmark))
        check("%s: the station is contacted again" % label, a.wait_for(r"SNRM answered", 60, mark) is not None)
        a.pause(10)
        text = a.since(mark)
        check("%s: no 42 or 23 on the way" % label,
              "status +39=42" not in text and "status +39=23" not in text)
        check("%s: the line is never detached" % label, "terminate and detach" not in text)
        check("%s: the subsystem stays enabled (no SYS-5649)" % label, subsystem_enabled(a))

    print("== 3. the partner hangs up and stops answering", flush=True)
    mark = hang_up(a, partner, "gone", False)
    check("gone: the XID is unanswered after the IOP's retries (21)",
          a.wait_for(r"status \+39=21 \(timeout\), code 0 - no XID response", 60, mark) is not None)
    check("gone: SSP ends the line, as for a partner that never answers",
          a.wait_for(r"terminated and detached", 90, mark) is not None)

    with a.changed:
        leaked = any(TOKEN.search(line) for line in a.lines)
    check("the router token never appears", not leaked)
finally:
    if failed:
        for g in guests:
            print("-- guest %s: SIM/36 trace (last lines)" % g.name.upper())
            print(emulator_lines(g))
    for g in guests:
        g.quit()
    if partner is not None:
        partner.quit()
    qa.stop()
    shutil.rmtree(TMP, ignore_errors=True)

print("%d passed, %d failed" % (passed, failed))
sys.exit(0 if failed == 0 and passed > 0 else 1)
