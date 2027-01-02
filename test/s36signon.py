"""Signing on to SSP from the volume gates, on any volume they run on.

The volume gates start sim36, IPL a volume and sign display stations on.  How
SSP asks for that differs between a volume fresh from autoinstall (r3, r4, r5,
r5.1 and the r5p printer variant) and the licensed SSP 7.5 volume, and this
module holds the one copy of those dialogues:

- a fresh volume's date was never set, so even an unattended IPL stops at
  the system console's IPL SIGN ON (User ID, Date, an empty Time, Overrides)
  and the other displays show "IPL is in progress" until it is answered;
  SSP 7.5's unattended IPL asks nothing;
- the IPL sign-on answers an unchanged date with SYS-5519 "Date not changed"
  (fresh volumes) and a changed one with SYS-5519 "Date or Time changed"
  (SSP 7.5); Enter goes on from either;
- Overrides Y reaches the IPL OVERRIDES MENU straight away on R5 and after
  the SYS-5519 confirmation on 7.5.  R5 paints the menu, and its programs
  panel, with a validation message already on its message line; the panels
  still work.  Each panel is
  painted more than once, so a field typed before the last paint is lost:
  wait for the screen to settle before typing;
- the system console's IPL SIGN ON lays its Time field on row 18 on R5 and
  row 17 on 7.5, so the monitor-console path finds fields by their labels.

API
---
port_base()
    S36_PORT_BASE as an int (default 2300): the multiplexer's port; station
    0.N listens on port_base() + N.

Emulator(config=None, argv=None, echo=False)
    One sim36 process with its monitor transcript collected on a thread.
    `config` is a command file for -c (default: sim36env.default_config());
    `argv` replaces the whole argument list.  Usable as a context manager:
    leaving it quits (or kills) the emulator.
    .command(line)                  type one monitor command
    .mark()                         the transcript length, for `after=`
    .text(after=0)                  the transcript from `after` as one string
    .wait_monitor(text, timeout=90, after=0)
                                    wait for a transcript line containing text
    .idle(seconds=30)               `wait idle` and wait for its report
    .listen(base=None, stations=range(1, 7))
                                    move the multiplexer to `base` and the
                                    stations' own listeners to base+N, when
                                    base (default port_base()) is not 2300
    .ipl(attended=False, idle=90)   set the IPL type, IPL and wait until the
                                    guest is idle; returns the mark taken
                                    before the IPL
    .console_ipl_sign_on(user, date=None, time_of_day=None, after=0, timeout=120)
                                    answer the IPL SIGN ON on the monitor's
                                    own console (the console has no TN5250
                                    client) and wait for MAIN.  `after` is
                                    the mark ipl() returned.  An empty Time
                                    gets S36_IPL_TIME or 120000; the date is
                                    left as shown unless given.  Returns
                                    False when the console was not asking
                                    (SSP 7.5 unattended), True when it
                                    signed on
    .quit()

connect(station, port=None, name=None, timeout=25)
    A tn5250drive.Session on the multiplexer (default port_base()) with
    `station` ("0.1") chosen at "Connect to workstation".

sign_on(session, user, emu=None, timeout=90)
    Sign a display station on from its SIGN ON display to MAIN.  Types the
    user ID, gives the console's IPL SIGN ON a time when it asks, lets the
    guest go idle when `emu` is given (a headless client can otherwise
    answer before the worker that painted SIGN ON has ended), presses Enter
    and answers SYS-5519 until MAIN.

ipl_sign_on(session, user, date=None, time_of_day=None, overrides=False, timeout=90)
    Answer the attended IPL's IPL SIGN ON on a TN5250 system console.  date
    and time default to what is shown (an empty Time gets S36_IPL_TIME or
    120000).  Returns "MAIN", or "OVERRIDES" when overrides=True and the IPL
    OVERRIDES MENU is up.

ipl_overrides(session, show_programs=True, timeout=60)
    From the IPL OVERRIDES MENU: option 2 (the programs run during the IPL)
    and back, then option 1, which ends the overrides and continues the IPL,
    to MAIN.  Returns the panel titles seen, in order.

settle(session)
    Wait until a screen stops changing (the panels above repaint).

Checked on r3, r4, r5 and r5.1 volumes fresh from autoinstall, the r5p variant
and the licensed SSP 7.5 volume.  Nothing here stores or prints guest screens;
callers print them only on failure.

A typical unattended gate:

    emu = Emulator()
    emu.listen()
    mark = emu.ipl()
    emu.console_ipl_sign_on("OPER", after=mark)   # no-op on SSP 7.5
    w2 = connect("0.1")
    sign_on(w2, "YVANJ", emu)
"""
import os
import re
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import sim36env  # noqa: E402
from tn5250drive import Session  # noqa: E402

MAIN_MENU = "Main System/36 help menu"
OVERRIDES_MENU = "IPL OVERRIDES MENU"
PROGRAMS_PANEL = "PROGRAMS TO BE RUN DURING IPL"


def port_base():
    return int(os.environ.get("S36_PORT_BASE", "2300"))


def default_time():
    return os.environ.get("S36_IPL_TIME", "120000")


class Emulator(object):
    """One sim36 process, driven through its monitor."""

    def __init__(self, config=None, argv=None, echo=False):
        if argv is None:
            argv = sim36env.command(config)
        self.proc = subprocess.Popen(argv, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, universal_newlines=True, bufsize=1)
        self.transcript = []
        self.changed = threading.Condition()
        self.echo = echo
        threading.Thread(target=self._collect, daemon=True).start()

    def _collect(self):
        for line in iter(self.proc.stdout.readline, ""):
            if self.echo:
                print(line, end="", flush=True)
            with self.changed:
                self.transcript.append(line)
                self.changed.notify_all()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.quit()

    def command(self, line):
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()

    def mark(self):
        with self.changed:
            return len(self.transcript)

    def text(self, after=0):
        with self.changed:
            return "".join(self.transcript[after:])

    def lines(self, after=0):
        """The transcript's lines since `after`, without the prompt: what the
        guest thread prints can follow it on the same line."""
        return [re.sub(r"^(?:sim36> )+", "", line) for line in self.text(after).splitlines()]

    def wait_monitor(self, text, timeout=90, after=0):
        deadline = time.time() + timeout
        with self.changed:
            while not any(text in line for line in self.transcript[after:]):
                left = deadline - time.time()
                if left <= 0:
                    raise TimeoutError("monitor did not report %r\n%s" % (text, "".join(self.transcript[-80:])))
                self.changed.wait(min(left, 0.25))

    def trace(self, classes, timeout=30):
        """Set the trace classes and wait until the monitor has applied them.

        The monitor reads its commands on its own thread, while a key reaches
        the guest over the station's socket.  Pressing a key straight after
        writing the command lets a loaded host run the guest's whole answer
        before the monitor gets to it, and the trace then misses it.  The
        monitor's "trace = ..." reply is printed once the classes are set.
        """
        mark = self.mark()
        self.command("trace %s" % classes)
        self.wait_monitor("trace = ", timeout=timeout, after=mark)

    def idle(self, seconds=30):
        mark = self.mark()
        self.command("wait idle %d" % seconds)
        self.wait_monitor("wait: guest is idle after", timeout=seconds + 15, after=mark)

    def listen(self, base=None, stations=range(1, 7)):
        base = port_base() if base is None else base
        if base == 2300:
            return
        self.command("set terminal multiplex listen 127.0.0.1:%d" % base)
        for station in stations:
            self.command("set station 0.%d listen 127.0.0.1:%d" % (station, base + station))

    def ipl(self, attended=False, idle=90):
        self.command("set machine ipl-type %s" % ("attend" if attended else "unattend"))
        mark = self.mark()
        self.command("ipl")
        self.command("wait idle %d" % idle)
        self.wait_monitor("wait: guest is idle after", timeout=idle + 15, after=mark)
        return mark

    # -- the monitor's own console --------------------------------------------
    def _console_screen(self, after):
        """Labels and values the console has been sent since `after`.

        The CLI console decodes every write into `console: PUT r,c '...'`
        lines; the last CLEAR starts the current screen.
        """
        lines = self.lines(after)
        start = max((n for n, line in enumerate(lines) if line.startswith("console: CLEAR")), default=0)
        puts = {}
        for line in lines[start:]:
            m = re.match(r"console: PUT (\d+),(\d+) '(.*)'$", line)
            if m:
                puts[(int(m.group(1)), int(m.group(2)))] = m.group(3)
        return puts

    def _console_fields(self):
        mark = self.mark()
        self.command("show console fields")
        deadline = time.time() + 15
        while time.time() < deadline:
            text = self.text(mark)
            if "console: field" in text or "no format table" in text:
                time.sleep(0.2)
                break
            time.sleep(0.05)
        return [(int(m.group(1)), int(m.group(2)), int(m.group(3)))
                for m in re.finditer(r"console: field\s+(\d+),(\d+)\s+length\s+(\d+)", self.text(mark))]

    def console_ipl_sign_on(self, user, date=None, time_of_day=None, after=0, timeout=120):
        """Answer the IPL SIGN ON on the monitor's console, if it is asking."""
        screen = self._console_screen(after)
        rows = {}
        for (row, col), text in screen.items():
            for label in ("User ID", "Date", "Time"):
                if re.match(re.escape(label) + r"\s+\.", text):
                    rows[label] = row
        if "User ID" not in rows or "Time" not in rows:
            return False
        fields = {row: col for row, col, _ in self._console_fields()}
        if any(rows[label] not in fields for label in rows):
            raise AssertionError("the console's IPL SIGN ON has no input field on rows %r" % rows)
        self.command("put console %d %d %s" % (rows["User ID"], fields[rows["User ID"]], user))
        if date and "Date" in rows:
            self.command("put console %d %d %s" % (rows["Date"], fields[rows["Date"]], date))
        shown = screen.get((rows["Time"], fields[rows["Time"]]), "").strip()
        if time_of_day or not shown:
            self.command("put console %d %d %s" % (rows["Time"], fields[rows["Time"]], time_of_day or default_time()))
        mark = self.mark()
        self.command("send console Enter")
        deadline = time.time() + timeout
        answered = 0
        while time.time() < deadline:
            text = self.text(mark)
            if MAIN_MENU in text:
                return True
            if "SYS-5519" in text and answered < 3:
                answered += 1
                self.idle(30)
                mark = self.mark()
                self.command("send console Enter")
                continue
            time.sleep(0.1)
        raise TimeoutError("the console never reached MAIN after its IPL sign-on\n" + self.text(mark)[-3000:])

    def quit(self):
        if self.proc.poll() is None:
            try:
                self.command("stop")
                self.command("quit")
                self.proc.wait(timeout=20)
            except (OSError, subprocess.TimeoutExpired):
                self.proc.kill()
                self.proc.wait()


def connect(station, port=None, name=None, timeout=25):
    """A TN5250 client on the multiplexer, put on `station`."""
    session = Session(port_base() if port is None else port, name=name or station).connect(timeout=timeout)
    session.wait_for_text("Connect to workstation", timeout=20)
    session.type_into("Connect to workstation", station)
    session.press("Enter")
    return session


def settle(session, quiet=0.75, timeout=10):
    session.settle(quiet=quiet, timeout=timeout)


def sign_on(session, user, emu=None, timeout=90):
    """From the station's SIGN ON display to MAIN."""
    session.wait_for_text("SIGN ON", timeout=timeout)
    session.type_into("User ID", user)
    session.fill_ipl_date_time()
    if emu is not None:
        emu.idle(30)
    session.press("Enter")
    session.wait_for_main(timeout=timeout)


def ipl_sign_on(session, user, date=None, time_of_day=None, overrides=False, timeout=90):
    """Answer the attended IPL's IPL SIGN ON on a TN5250 system console."""
    session.wait_for_text("IPL SIGN ON", timeout=timeout)
    settle(session)
    session.type_into("User ID", user)
    if date:
        session.type_into("Date", date)
    if time_of_day:
        session.type_into("Time", time_of_day)
    else:
        session.fill_ipl_date_time()
    if overrides:
        session.type_into("Overrides?", "Y")
    session.press("Enter")
    deadline = time.monotonic() + timeout
    answered = 0
    while time.monotonic() < deadline:
        with session.lock:
            at_main = session.screen.contains(MAIN_MENU)
            at_overrides = session.screen.contains(OVERRIDES_MENU)
            confirm = session.screen.contains("SYS-5519") and session.screen.contains("Press Enter")
        if at_main:
            return "MAIN"
        if at_overrides:
            settle(session)
            return "OVERRIDES"
        if confirm and answered < 3:
            answered += 1
            mark = session.generation
            session.press("Enter")
            try:
                session.wait_for_change(timeout=max(0.1, deadline - time.monotonic()), since=mark)
            except TimeoutError:
                pass
            continue
        time.sleep(0.05)
    raise TimeoutError("%s: the IPL sign-on reached neither MAIN nor the overrides menu. Screen was:\n%s"
                       % (session.name, session.screen.text()))


def _choose(session, option, panel, timeout):
    settle(session)
    session.type_into("Option", option)
    session.press("Enter")
    session.wait_for_text(panel, timeout=timeout)
    settle(session)


def ipl_overrides(session, show_programs=True, timeout=60):
    """IPL OVERRIDES MENU: optionally show the IPL programs, then continue."""
    seen = []
    session.wait_for_text(OVERRIDES_MENU, timeout=timeout)
    seen.append(OVERRIDES_MENU)
    if show_programs:
        _choose(session, "2", PROGRAMS_PANEL, timeout)
        seen.append(PROGRAMS_PANEL)
        # Informational with the shipped defaults: Enter accepts it.
        session.press("Enter")
        session.wait_for_text(OVERRIDES_MENU, timeout=timeout)
        seen.append(OVERRIDES_MENU)
    _choose(session, "1", MAIN_MENU, timeout)
    seen.append(MAIN_MENU)
    return seen
