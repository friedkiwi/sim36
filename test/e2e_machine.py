"""The machine and the sign-on the end-to-end gates (test/e2e-*.py) share.

A gate starts one sim36 on its autoinstall volume (test/gate-volume.sh picks
it; the gates need one, not the licensed SSP 7.5 volume), connects a TN5250
client to the console through the station multiplexer and signs on there to
the command display.  The printer the release's SSP configuration names is
a `txtout` printer, so every spool file it prints lands as one text file in
a folder the gate reads:

  r5               displays at 0.1..0.6 and the system printer at 1.0, as
                   test/autoinstall-volume-setup.py configured them
  r3, r4, r5.1 ... SSP's own configuration: the console at 0.0 and the
                   system printer at 0.1

The sign-on here is deliberately small; it follows the r5 gates
(multi_session_signon, stop_system_message_waiting) and moves to the shared
sign-on helper once that lands.

SIM36, SIM36_VOLUME and friends: see sim36env.py.  S36_PORT_BASE moves the
multiplexer port (default 2300).
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import sim36env  # noqa: E402
from tn5250drive import Session  # noqa: E402

READY = "Ready for option number or command"


def gate_volume():
    """The autoinstall volume and its release, or exit 77 (skipped).

    The licensed SSP 7.5 volume does not serve: these gates read guest
    output into their logs, and the r5 printer topology is the fixture's.
    """
    path, release = sim36env.gate_volume()
    if not path or release == "licensed" or not os.path.isfile(path):
        print("SKIP: no autoinstall volume for %s (set SIM36_AUTOINSTALL_MEDIA; the "
              "autoinstall_volume_<release> fixture builds it)" % os.environ.get("SIM36_GATE_RELEASES", "-"))
        sys.exit(77)
    return sim36env.monitor_path(path), release


def printer_station(release):
    return "1.0" if release == "r5" else "0.1"


class Machine(object):
    """One sim36 on `volume` (an overlay: nothing reaches the image)."""

    def __init__(self, volume, release, extra=()):
        self.release = release
        self.port = int(os.environ.get("S36_PORT_BASE", "2300"))
        self.tmp = tempfile.mkdtemp(prefix="sim36-e2e-")
        self.printed = os.path.join(self.tmp, "printer")
        os.mkdir(self.printed)
        lines = ["attach disk0 %s overlay" % volume,
                 "set terminal multiplex listen 127.0.0.1:%d" % self.port,
                 "set machine ipl-type unattend",
                 "set station 0.0 role console"]
        printer = printer_station(release)
        if release == "r5":
            for n in range(1, 7):
                lines.append("set station 0.%d role display" % n)
                lines.append("set station 0.%d listen 127.0.0.1:%d" % (n, self.port + n))
        lines.append("set station %s role printer" % printer)
        lines.append("set station %s output txtout %s" % (printer, sim36env.monitor_path(self.printed)))
        lines.extend(extra)
        self.config = os.path.join(self.tmp, "machine.sim")
        with open(self.config, "w") as f:
            f.write("\n".join(lines) + "\n")
        # Temporary files (a panic dump among them) go to the gate's folder.
        env = dict(os.environ, TMPDIR=self.tmp, TMP=self.tmp, TEMP=self.tmp)
        self.proc = subprocess.Popen([sim36env.exe(), "-c", self.config], cwd=ROOT, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     universal_newlines=True, bufsize=1, env=env)
        self.transcript = []
        self.changed = threading.Condition()
        self.session = None
        threading.Thread(target=self._collect, daemon=True).start()

    def _collect(self):
        for line in self.proc.stdout:
            with self.changed:
                self.transcript.append(line)
                self.changed.notify_all()
        with self.changed:
            self.changed.notify_all()

    def command(self, line):
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()

    def mark(self):
        with self.changed:
            return len(self.transcript)

    def wait_monitor(self, text, timeout=90, after=0):
        deadline = time.time() + timeout
        with self.changed:
            while True:
                for line in self.transcript[after:]:
                    if text in line:
                        return line
                left = deadline - time.time()
                if left <= 0:
                    raise TimeoutError("monitor did not report %r" % text)
                self.changed.wait(min(left, 0.25))

    def idle(self, seconds=30):
        mark = self.mark()
        self.command("wait idle %d" % seconds)
        self.wait_monitor("wait: guest is idle after", timeout=seconds + 15, after=mark)

    def ipl(self, seconds=120):
        self.command("ipl")
        self.idle(seconds)

    def sign_on(self, user="E2E", station="0.0", timeout=180):
        """Sign `station` on as `user` and wait for the command display."""
        s = Session(self.port, name="W1").connect(timeout=25)
        self.session = s
        s.wait_for_text("Connect to workstation", timeout=20)
        s.type_into("Connect to workstation", station)
        s.press("Enter")
        s.wait_for_text("SIGN ON", timeout=timeout)
        s.type_into("User ID", user)
        s.fill_ipl_date_time()
        # Let the task that painted SIGN ON end before answering it.
        self.idle()
        s.press("Enter")
        wait_ready(s, timeout)
        return s

    def stop_system(self, timeout=300):
        """STOP SYSTEM from the command line; True once SSP has stopped.

        SSP answers SYS-5676 at once and queues SYS-5677 for the console
        when the system has stopped; the gate sees the end as the machine
        going idle with no task left but the system's own.
        """
        enter_command(self.session, "STOP SYSTEM")
        self.idle(timeout)

    def printed_jobs(self):
        """The completed printer jobs, in order: (name, text).

        A job is complete, and its file appears, once SSP's spool writer has
        ended it: at the Clear Printer before the next spool file, or at the
        writer's end of queue (a form feed, then AVPP to line 1 on its own)
        once no file is left.  No `prtend` is needed.
        """
        jobs = []
        for name in sorted(os.listdir(self.printed)):
            if name.endswith(".txt"):
                with open(os.path.join(self.printed, name), encoding="utf-8", errors="replace") as f:
                    jobs.append((name, f.read()))
        return jobs

    def monitor_tail(self, n=40, keep=lambda line: True):
        with self.changed:
            lines = [line for line in self.transcript if keep(line)]
        return "".join(lines[-n:])

    def quit(self):
        if self.session is not None:
            self.session.close()
            self.session = None
        if self.proc.poll() is None:
            try:
                self.command("quit")
                self.proc.wait(timeout=30)
            except (OSError, subprocess.TimeoutExpired):
                self.proc.kill()
                self.proc.wait()
        shutil.rmtree(self.tmp, ignore_errors=True)


def wait_ready(s, timeout=120, also=None):
    """Wait for the command display (or `also`), answering the
    Press-Enter-to-continue warnings a sign-on on a fresh volume shows."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        with s.lock:
            if s.screen.contains(READY) or (also and s.screen.contains(also)):
                return
            warned = s.screen.contains("Press Enter to continue") and s.screen.contains("SYS-55")
            invited = s.invited.is_set()
        if warned and invited:
            s.press("Enter")
            time.sleep(0.5)
            continue
        time.sleep(0.1)
    raise TimeoutError("%s: %r never appeared. Screen was:\n%s" % (s.name, also or READY, s.screen.text()))


def run_command(m, text, timeout=600):
    """Enter `text` and wait until SSP has done it: the screen changed, the
    guest went idle and the command display is back."""
    s = m.session
    mark = s.generation
    enter_command(s, text)
    s.wait_for_change(timeout=timeout, since=mark)
    m.idle(timeout)
    wait_ready(s, timeout)


def command_field(s, timeout=60):
    """The command line (the first input field on rows 20-24), once the guest
    invites input on it: a panel can arrive in several records."""
    def locate(screen):
        return next((f for f in screen.input_fields() if f.row >= 20), None)
    field = s.wait_for_field(locate, timeout)
    if field is None:
        raise LookupError("%s: no command line. Screen was:\n%s" % (s.name, s.screen.text()))
    return field


def enter_command(s, text):
    """Type `text` on the command line (or the input line) and press Enter."""
    field = command_field(s)
    with s.lock:
        s._type(field, text)
    s.press("Enter")


class Checks(object):
    def __init__(self):
        self.passed = self.failed = 0

    def __call__(self, name, ok, detail=""):
        print("  %-62s %s%s" % (name, "PASS" if ok else "FAIL", "" if ok or not detail else "  (%s)" % detail),
              flush=True)
        if ok:
            self.passed += 1
        else:
            self.failed += 1
        return ok

    def summary(self):
        print("%d passed, %d failed" % (self.passed, self.failed))
        return 0 if self.failed == 0 else 1


def lines_matching(text, pattern):
    return [line for line in text.splitlines() if re.search(pattern, line)]
