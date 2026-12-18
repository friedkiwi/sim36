#!/usr/bin/env python3
"""Configure display stations on a volume fresh from autoinstall.

    autoinstall-volume-setup.py [--layout r5|r5p] <volume>

autoinstall leaves the 8-inch releases with SSP's own work-station
configuration: the console at 0.0 and the system printer at 0.1.  The volume
gates' machines (test/default-machine.sim.in) have displays at 0.1..0.6, and
SSP 5 signs on only the stations its configuration names.  This runs CNFIGSSP
the way an operator would and applies the result to the master configuration
("display stations and printers").  SSP then stops for an IPL from disk; the
volume is left there.  It is attached read-write and changed in place.

Layouts (display stations are device code 11, the emulator's default 3180
Model 2; the printer is AA):

  r5   (default) displays at 0.1..0.6, the system printer moved to 1.0: the
       r5 fixture, built on the volume autoinstall just made
  r5p  the printer topology of etc/sim36.sim and
       test/default-printer-machine.sim.in: the system printer at 0.1,
       displays at 0.2..0.6, nothing at 1.0.  The r5p fixture runs this on a
       copy of the r5 volume, so it starts from the r5 layout.

Checked on R5; nothing from the volume is kept in the repository.

SIM36         the sim36 executable
S36_PORT_BASE the multiplexer port (default 2300)
"""
import os
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import s36signon  # noqa: E402
import sim36env  # noqa: E402
from tn5250drive import Session  # noqa: E402

DISPLAY_CODE = "11"
PRINTER_CODE = "AA"
NONE = "  "

# (port, address) -> device code on CNFIGSSP's WORK STATION DEFINITION, and
# the system printer's address, per layout.
LAYOUTS = {
    "r5": ({(0, 1): DISPLAY_CODE, (0, 2): DISPLAY_CODE, (0, 3): DISPLAY_CODE, (0, 4): DISPLAY_CODE,
            (0, 5): DISPLAY_CODE, (0, 6): DISPLAY_CODE, (1, 0): PRINTER_CODE},
           "display stations at 0.1..0.6, the system printer at 1.0"),
    "r5p": ({(0, 1): PRINTER_CODE, (0, 2): DISPLAY_CODE, (0, 3): DISPLAY_CODE, (0, 4): DISPLAY_CODE,
             (0, 5): DISPLAY_CODE, (0, 6): DISPLAY_CODE, (1, 0): NONE},
            "the system printer at 0.1, display stations at 0.2..0.6"),
}


class Machine(object):
    """One sim36 process with the volume attached read-write."""

    def __init__(self, volume, port):
        self.port = port
        fd, self.config = tempfile.mkstemp(prefix="sim36-setup-", suffix=".sim")
        with os.fdopen(fd, "w") as f:
            f.write("attach disk0 %s rw\n" % volume)
            f.write("set terminal multiplex listen 127.0.0.1:%d\n" % port)
            f.write("set machine ipl-type unattend\n")
        self.proc = subprocess.Popen([sim36env.exe(), "-c", self.config], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     universal_newlines=True, bufsize=1)
        self.transcript = []
        self.changed = threading.Condition()
        threading.Thread(target=self._collect, daemon=True).start()

    def _collect(self):
        for line in self.proc.stdout:
            with self.changed:
                self.transcript.append(line)
                self.changed.notify_all()

    def command(self, line):
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()

    def wait_monitor(self, text, timeout=120, after=0):
        deadline = time.time() + timeout
        with self.changed:
            while not any(text in line for line in self.transcript[after:]):
                left = deadline - time.time()
                if left <= 0:
                    raise TimeoutError("monitor did not report %r" % text)
                self.changed.wait(min(left, 0.25))

    def idle(self, seconds=30):
        mark = len(self.transcript)
        self.command("wait idle %d" % seconds)
        self.wait_monitor("wait: guest is idle after", timeout=seconds + 10, after=mark)

    def sign_on(self):
        """IPL and sign W1 (0.0) on to MAIN."""
        self.command("ipl")
        self.idle(120)
        session = Session(self.port, name="W1").connect(timeout=25)
        session.wait_for_text("Connect to workstation", timeout=20)
        session.type_into("Connect to workstation", "0.0")
        session.press("Enter")
        s36signon.sign_on(session, "SETUP", emu=self, timeout=120)
        return session

    def tail(self):
        lines = [line for line in self.transcript if not line.startswith("console: ")]
        return "".join(lines[-15:])

    def quit(self):
        try:
            self.command("quit")
            self.proc.wait(timeout=30)
        except Exception:  # noqa: BLE001 - it goes either way
            self.proc.kill()
        os.unlink(self.config)


def command_line(session, text):
    with session.lock:
        fields = [f for f in session.screen.input_fields() if f.row >= 20]
    if not fields:
        raise LookupError("no command line on W1")
    session.type_field(session.screen.fields.index(fields[0]), text)
    session.press("Enter")


def option(session, wait_for, value, label="Option", timeout=300):
    session.wait_for_text(wait_for, timeout=timeout)
    session.type_into(label, value)
    session.press("Enter")


def field_holding(session, value):
    with session.lock:
        for f in session.screen.input_fields():
            if session.screen.field_value(f).strip() == value:
                return f
    raise LookupError("no input field holds %r" % value)


def type_at(session, row, col, text):
    with session.lock:
        if session.screen.field_at(row, col) is None:
            raise LookupError("no field at r%d c%d" % (row, col))
    session.type_at(row, col, text)


def configure_stations(w1, layout):
    codes, _ = LAYOUTS[layout]
    command_line(w1, "CNFIGSSP")
    option(w1, "CNFIGSSP  -  MAIN MENU", "2")
    option(w1, "CONFIGURATION MEMBER DEFINITION", "1")   # change SYSCNFIG
    w1.wait_for_text("CONFIGURATION MEMBER DESCRIPTION", timeout=120)
    w1.press("Enter")
    option(w1, "CONFIGURATION MEMBER MENU", "1")         # stations and printers
    option(w1, "DISPLAY STATION AND PRINTER MENU", "1")  # local ones
    w1.wait_for_text("3262 PRINTER DEFINITION", timeout=120)
    w1.press("Enter")
    w1.wait_for_text("WORK STATION DEFINITION", timeout=120)
    w1.settle(quiet=0.75, timeout=10)
    console = field_holding(w1, "30")      # port 0, address 0
    for (port, address), code in sorted(codes.items()):
        type_at(w1, console.row + port, console.col + 6 * address, code)
    w1.press("Enter")
    w1.wait_for_text("12.1", timeout=120)  # addresses 6..11: as they are
    w1.press("Enter")
    option(w1, "DISPLAY STATION AND PRINTER MENU", "8")  # the system printer
    w1.wait_for_text("SYSTEM PRINTER ASSIGNMENT", timeout=120)
    w1.settle(quiet=0.75, timeout=10)
    with w1.lock:
        at = w1.screen.find("P1")
    if at is None:
        raise LookupError("no printer P1 on the system printer assignment")
    type_at(w1, at[0], at[1] - 2, "*")     # the field left of the name
    w1.press("Enter")
    option(w1, "DISPLAY STATION AND PRINTER MENU", "11")
    option(w1, "CONFIGURATION MEMBER MENU", "5")          # save
    w1.wait_for_text("Configuration member has been saved", timeout=120)
    step("CNFIGSSP: applying the display stations and printers")
    option(w1, "CNFIGSSP  -  MAIN MENU", "12")
    w1.wait_for_text("CONFIGURATION MEMBER DEFINITION", timeout=120)
    w1.press("Enter")
    option(w1, "CHANGE MASTER CONFIGURATION", "3", label="Specify area to be updated")
    w1.wait_for_text("Do you want a printout", timeout=600)
    command_line(w1, "N")
    w1.wait_for_text("IPL from disk", timeout=600)
    w1.press("Enter")


def step(what):
    print("setup: " + what, flush=True)


def phase(volume, port, what, work):
    """Run work(W1) on a fresh machine signed on to MAIN."""
    step(what)
    machine = Machine(volume, port)
    w1 = None
    try:
        w1 = machine.sign_on()
        work(w1, machine)
    except Exception as e:  # noqa: BLE001 - reported, the fixture fails
        print("setup: FAILED: %s" % e, flush=True)
        print(machine.tail(), flush=True)
        if w1 is not None:
            print(w1.screen.text(), flush=True)
        raise
    finally:
        if w1 is not None:
            w1.close()
        machine.quit()


def main():
    args = sys.argv[1:]
    layout = "r5"
    if len(args) == 3 and args[0] == "--layout" and args[1] in LAYOUTS:
        layout, args = args[1], args[2:]
    if len(args) != 1:
        print("usage: autoinstall-volume-setup.py [--layout %s] <volume>" % "|".join(sorted(LAYOUTS)))
        return 2
    volume = sim36env.monitor_path(args[0])
    port = int(os.environ.get("S36_PORT_BASE", "2300"))

    def apply(w1, machine):
        configure_stations(w1, layout)
        # SSP now stops the machine for an IPL from disk, with the
        # configuration on disk: the volume is left there, ready for the
        # gates' IPLs.  (An IPL and STOP SYSTEM here, in a second process,
        # left 0.1 unable to sign on in later IPLs; not investigated.)
        time.sleep(10)

    try:
        phase(volume, port, "CNFIGSSP: " + LAYOUTS[layout][1], apply)
    except Exception:  # noqa: BLE001 - phase() reported it
        return 1
    print("setup: done", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
