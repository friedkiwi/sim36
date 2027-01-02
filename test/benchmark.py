#!/usr/bin/env python3
"""Time SIM/36 on work an operator does, on either control storage processor.

    benchmark.py --prepare INSTALLED --machine M --volume VOLUME
    benchmark.py --machine M --volume VOLUME [--repeat 3] [--json OUT]
    benchmark.py --compare A.json B.json ...

--prepare copies a disk that `autoinstall` built (r5.1 for as36, r5.1-csp for
microcode), enters the benchmark's own programs with SEU, compiles them and
makes the data files.  It runs once for each disk.  The timed runs attach the
prepared disk as an overlay, so each one starts from the same disk.

docs/benchmark.md describes the steps, the numbers and the options.

Timed runs must not overlap: each one holds an exclusive lock on --lock
(default: $SIM36_BENCH_LOCK, else sim36-bench.lock in the temporary folder).
Everything else that is timed on the same host must take the same lock.
"""
import argparse
import contextlib
import fcntl
import hashlib
import json
import math
import os
import re
import shlex
import shutil
import signal
import socket
import statistics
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

READY = "Ready for option number or command"
LIBRARY = "BNLIB"

# Change WORKLOAD whenever a program, a size or a step changes: results of
# different workloads do not compare, and --compare says so.
WORKLOAD = 1
RECORDS = 2000        # records in BNDATA, the file the steps read and write
RPG_ROUNDS = 5        # rounds of arithmetic for each record
BASIC_RECORDS = 500
COBOL_ROUNDS = 5
SEU_LINES = 4
PRINT_RECORDS = 500
COPY_RECORDS = 8 * RECORDS


# ---- the programs -----------------------------------------------------------------

def spec(*columns):
    """One 80-column specification from (column, text) pairs, 1-based."""
    line = [" "] * 80
    for col, text in columns:
        for i, ch in enumerate(text):
            line[col - 1 + i] = ch
    return "".join(line).rstrip()


def calc(factor1="", operation="", factor2="", result="", length="", decimals="", less="", when=""):
    return spec((6, "C"), (10, when), (18, factor1), (28, operation), (33, factor2), (43, result),
                (49, length.rjust(3) if length else ""), (52, decimals), (56, less))


# BNRPG writes RECORDS records (number, key, text) and prints their count and
# the sum of the keys.  The keys are KEY = (KEY * 37 + 11) mod 99991.
RPG = [
    spec((6, "H"), (75, "BNRPG")),
    spec((6, "F"), (7, "BNDATA"), (15, "O"), (19, "F"), (20, "2560"), (24, "  64"), (40, "DISK")),
    spec((6, "F"), (7, "REPORT"), (15, "O"), (19, "F"), (20, " 132"), (24, " 132"), (40, "PRINTER")),
    calc("", "Z-ADD", "1", "KEY", "5", "0"),
    calc("RECORD", "TAG"),
    calc("", "Z-ADD", "0", "ROUND", "3", "0"),
    calc("AGAIN", "TAG"),
    calc("KEY", "MULT", "37", "WORK", "9", "0"),
    calc("", "ADD", "11", "WORK"),
    calc("WORK", "DIV", "99991", "QUOT", "5", "0"),
    calc("", "MVR", "", "KEY"),
    calc("", "ADD", "1", "ROUND"),
    calc("ROUND", "COMP", str(RPG_ROUNDS), less="21"),
    calc("", "GOTO", "AGAIN", when="21"),
    calc("", "ADD", "1", "COUNT", "5", "0"),
    calc("", "ADD", "KEY", "SUM", "11", "0"),
    calc("", "EXCPT"),
    calc("COUNT", "COMP", str(RECORDS), less="20"),
    calc("", "GOTO", "RECORD", when="20"),
    spec((6, "C"), (28, "SETON"), (54, "LR")),
    spec((6, "O"), (7, "BNDATA"), (15, "E")),
    spec((6, "O"), (32, "COUNT"), (40, "   5")),
    spec((6, "O"), (32, "KEY"), (40, "  10")),
    spec((6, "O"), (40, "  30"), (45, "'SIM36 BENCHMARK REC'")),
    spec((6, "O"), (7, "REPORT"), (15, "T"), (18, "1"), (24, "LR")),
    spec((6, "O"), (40, "  13"), (45, "'RPG RECORDS'")),
    spec((6, "O"), (32, "COUNT"), (38, "Z"), (40, "  20")),
    spec((6, "O"), (40, "  28"), (45, "'KEY SUM'")),
    spec((6, "O"), (32, "SUM"), (38, "Z"), (40, "  42")),
]

# BNCOB reads the sorted file, checks its order, computes and prints totals.
COBOL = """\
       IDENTIFICATION DIVISION.
       PROGRAM-ID. BNCOB.
       ENVIRONMENT DIVISION.
       CONFIGURATION SECTION.
       SOURCE-COMPUTER. IBM-S36.
       OBJECT-COMPUTER. IBM-S36.
       INPUT-OUTPUT SECTION.
       FILE-CONTROL.
           SELECT IN-FILE ASSIGN TO DISK-BNSORT.
           SELECT PRT-FILE ASSIGN TO PRINTER-REPORT.
       DATA DIVISION.
       FILE SECTION.
       FD  IN-FILE LABEL RECORDS ARE STANDARD
           BLOCK CONTAINS 40 RECORDS.
       01  IN-REC.
           05  IN-COUNT PIC 9(5).
           05  IN-KEY   PIC 9(5).
           05  IN-TEXT  PIC X(54).
       FD  PRT-FILE LABEL RECORDS ARE OMITTED.
       01  PRT-REC PIC X(132).
       WORKING-STORAGE SECTION.
       77  WS-EOF   PIC X VALUE 'N'.
       77  WS-LAST  PIC 9(5) VALUE 0.
       77  WS-N     PIC 9(5) VALUE 0.
       77  WS-BAD   PIC 9(5) VALUE 0.
       77  WS-I     PIC 9(3) VALUE 0.
       77  WS-SUM   PIC 9(11) COMP-3 VALUE 0.
       77  WS-MIX   PIC 9(11) COMP-3 VALUE 0.
       01  WS-LINE.
           05  FILLER PIC X(13) VALUE 'COBOL RECORDS'.
           05  L-N    PIC ZZZZZZ9.
           05  FILLER PIC X(11) VALUE ' OUT OF SEQ'.
           05  L-BAD  PIC ZZZZZZ9.
           05  FILLER PIC X(8)  VALUE ' KEY SUM'.
           05  L-SUM  PIC Z(13)9.
           05  FILLER PIC X(4)  VALUE ' MIX'.
           05  L-MIX  PIC Z(13)9.
       PROCEDURE DIVISION.
       MAIN-PARA.
           OPEN INPUT IN-FILE OUTPUT PRT-FILE.
           PERFORM READ-PARA.
           PERFORM WORK-PARA UNTIL WS-EOF = 'Y'.
           MOVE WS-N TO L-N.
           MOVE WS-BAD TO L-BAD.
           MOVE WS-SUM TO L-SUM.
           MOVE WS-MIX TO L-MIX.
           WRITE PRT-REC FROM WS-LINE.
           CLOSE IN-FILE PRT-FILE.
           STOP RUN.
       WORK-PARA.
           ADD 1 TO WS-N.
           IF IN-KEY LESS THAN WS-LAST ADD 1 TO WS-BAD.
           MOVE IN-KEY TO WS-LAST.
           ADD IN-KEY TO WS-SUM.
           MOVE 0 TO WS-I.
           PERFORM MIX-PARA @ROUNDS@ TIMES.
           PERFORM READ-PARA.
       MIX-PARA.
           ADD 1 TO WS-I.
           COMPUTE WS-MIX = WS-MIX + IN-KEY * WS-I.
       READ-PARA.
           READ IN-FILE AT END MOVE 'Y' TO WS-EOF.
""".replace("@ROUNDS@", str(COBOL_ROUNDS)).splitlines()

# BNBAS writes a file, reads it back and prints totals.  BASIC's numbers hold
# six digits, so its keys are mod 9973.
BASIC = """\
5 DIM A$*54
10 INTEGER I
20 K=1
30 T=0
40 OPEN #1: "NAME=BNBASF,NEW,RECL=64,RECORDS=@N@",INTERNAL,SEQUENTIAL,OUTPUT
50 FOR I=1 TO @N@
60 K=MOD(K*37+11,9973)
70 T=T+SQR(K)
80 WRITE #1,USING 90: I,K,"SIM36 BENCHMARK REC"
90 FORM N 5,N 5,C 54
100 NEXT I
110 CLOSE #1:
120 OPEN #1: "NAME=BNBASF",INTERNAL,SEQUENTIAL,INPUT
130 S=0
140 C=0
150 READ #1,USING 90: J,K,A$ EOF 190
160 S=MOD(S+K,9973)
170 C=C+1
180 GOTO 150
190 CLOSE #1,FREE:
200 PRINT #255: "BASIC RECORDS";C;"KEYS";S;"ROOTS";INT(T)
210 END
""".replace("@N@", str(BASIC_RECORDS)).splitlines()

# The sort's specifications: 64-byte records in the order of the key.
SORT = [spec((6, "HSORTR"), (17, "5"), (18, "A"), (28, "X"), (29, "  64")),
        spec((6, "I")),
        spec((6, "FNC"), (9, "   6"), (13, "  10")),
        spec((6, "FDC"), (9, "   1"), (13, "  64")),
        "// END"]

# The procedures: ?1? is the file to make, ?2? how long it stays (T until it
# is deleted, S for the job).
PROCEDURES = {
    "BNPRPG": ["// LOAD BNRPG,BNLIB",
               "// FILE NAME-BNDATA,LABEL-?1?,RECORDS-%d,RETAIN-?2?" % RECORDS,
               "// RUN"],
    "BNPSRT": ["// LOAD #GSORT",
               "// FILE NAME-INPUT,LABEL-BNDATA",
               "// FILE NAME-OUTPUT,LABEL-?1?,RECORDS-%d,RETAIN-?2?" % RECORDS,
               "// RUN"] + SORT,
    # Makes BNBIG, the file the copy step copies: BNDATA eight times.
    "BNPBIG": ["// LOAD #GSORT"]
              + ["// FILE NAME-INPUT%s,LABEL-BNDATA,DISP-SHRRR" % (n if n > 1 else "") for n in range(1, 9)]
              + ["// FILE NAME-OUTPUT,LABEL-BNBIG,RECORDS-%d,RETAIN-T" % COPY_RECORDS, "// RUN"] + SORT,
    "BNPPRT": ["// LOAD $COPY",
               "// FILE NAME-COPYIN,LABEL-BNDATA,DISP-SHRRR",
               "// RUN",
               "// COPYFILE OUTPUT-PRINT",
               "// SELECT RECORD,FROM-1,TO-%d" % PRINT_RECORDS,
               "// END"],
    "BNPCOB": ["// LOAD BNCOB,BNLIB", "// FILE NAME-BNSORT,LABEL-BNSORT", "// RUN"],
}


def keys(count, rounds=1, modulus=99991):
    """The keys BNRPG and BNBAS make."""
    key = 1
    for _ in range(count):
        for _ in range(rounds):
            key = (key * 37 + 11) % modulus
        yield key


RPG_SUM = sum(keys(RECORDS, RPG_ROUNDS))
COBOL_MIX = RPG_SUM * sum(range(1, COBOL_ROUNDS + 1))
BASIC_SUM = sum(keys(BASIC_RECORDS, 1, 9973)) % 9973
BASIC_ROOTS = sum(math.sqrt(k) for k in keys(BASIC_RECORDS, 1, 9973))


# ---- the emulator and its console -------------------------------------------------

class StepFailed(Exception):
    pass


class Console(Session):
    """A Session that wakes its waiters on each record instead of polling, and
    adds up the time the script takes to answer.

    `settle` is for the microcode CSP.  Its console is a display station that
    the client mirrors: the client gets every repaint, each typed key's too,
    and each one looks like an invitation to type.  A panel is complete there
    once nothing has changed for `settle` seconds."""

    def __init__(self, *args, settle=0.0, **kwargs):
        super().__init__(*args, **kwargs)
        self.settle_seconds = settle
        self.arrived = threading.Condition()
        self.last_record = time.monotonic()
        self.script_seconds = 0.0

    def _record(self, record):
        super()._record(record)
        with self.arrived:
            self.last_record = time.monotonic()
            self.arrived.notify_all()

    def press(self, *args, **kwargs):
        self.script_seconds += time.monotonic() - self.last_record
        return super().press(*args, **kwargs)

    def ready(self):
        """A read is outstanding: the guest has painted the whole panel."""
        return self.invited.is_set() and self.screen.last_read is not None

    def until(self, test, timeout, what):
        """Wait until test(screen) is true while the guest waits for input."""
        deadline = time.monotonic() + timeout
        with self.arrived:
            while True:
                with self.lock:
                    found = self.ready() and test(self.screen)
                quiet = time.monotonic() - self.last_record
                if found and quiet >= self.settle_seconds:
                    return found
                left = deadline - time.monotonic()
                if left <= 0:
                    raise StepFailed("no %s within %d s" % (what, timeout))
                self.arrived.wait(max(self.settle_seconds - quiet, 0.001) if found else min(left, 1.0))


def process_named(pid, executable):
    """`pid` or its first descendant that runs `executable` (a --prefix command
    may start the emulator as its child)."""
    wanted = os.path.realpath(executable)
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        parents = {}
        for name in os.listdir("/proc"):
            if name.isdigit():
                with contextlib.suppress(OSError):
                    with open("/proc/%s/stat" % name) as f:
                        parents.setdefault(int(f.read().rsplit(")", 1)[1].split()[1]), []).append(int(name))
        queue = [pid]
        while queue:
            p = queue.pop(0)
            with contextlib.suppress(OSError):
                if os.readlink("/proc/%d/exe" % p) == wanted:
                    return p
            queue += parents.get(p, [])
        time.sleep(0.02)
    raise StepFailed("the emulator did not start")


class Machine(object):
    def __init__(self, options, volume, mode):
        self.native = options.machine == "as36"
        self.tmp = tempfile.mkdtemp(prefix="sim36-bench-")
        self.printed = os.path.join(self.tmp, "printer")
        os.mkdir(self.printed)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        lines = []
        if not self.native:
            lines += ["set machine csp-type microcode", "set machine model 5362",
                      'set firmware 5362 "%s"' % sim36env.monitor_path(options.firmware),
                      "set firmware 5362-panel none"]
        lines += ['attach disk0 "%s" %s' % (sim36env.monitor_path(volume), mode),
                  "set terminal multiplex listen 127.0.0.1:%d" % self.port,
                  "set machine ipl-type unattend",
                  "set station 0.0 role console",
                  "set station 0.1 role printer",
                  'set station 0.1 output txtout "%s"' % self.printed]
        config = os.path.join(self.tmp, "machine.sim")
        with open(config, "w") as f:
            f.write("\n".join(lines) + "\n")
        self.console = None
        self.emu = s36signon.Emulator(argv=shlex.split(options.prefix) + [options.sim36, "-c", config])
        try:
            self.pid = process_named(self.emu.proc.pid, options.sim36)
            self.emu.wait_monitor("type 'help' for commands", 30)
            if "error:" in self.emu.text():
                raise StepFailed(next(line for line in self.emu.text().splitlines() if "error:" in line))
        except BaseException:
            self.emu.proc.kill()
            self.emu.proc.wait()
            shutil.rmtree(self.tmp, ignore_errors=True)
            raise

    # -- what is measured --------------------------------------------------------

    def processor_seconds(self):
        """User and system time of the emulator process (its CPU clock)."""
        return time.clock_gettime((~self.pid << 3) | 2)

    def instructions(self):
        """(MSP, CSP, work station controller) instructions so far."""
        counts = []
        commands = [("show cpu", r"instructions=(\d+)")]
        if not self.native:
            commands.append(("show csp", r"CSP/I C0: (\d+) instructions"))
        for command, pattern in commands:
            mark = self.emu.mark()
            self.emu.command(command)
            deadline = time.monotonic() + 30
            while not (found := re.search(pattern, self.emu.text(mark))):
                if time.monotonic() > deadline:
                    raise StepFailed("'%s' shows no instruction count" % command)
                time.sleep(0.001)
            if command == "show csp":
                status = re.search(r"CSP: (\d+) instructions, .*", self.emu.text(mark))
                if not status.group(0).rstrip().endswith("running"):
                    raise StepFailed("the CSP stopped: " + status.group(0))
                counts.append(int(status.group(1)))
            counts.append(int(found.group(1)))
        return counts + [0] * (3 - len(counts))

    # -- the console -------------------------------------------------------------

    def start_ipl(self):
        self.emu.command("ipl")
        s = self.console = Console(self.port, name="W1", settle=0.0 if self.native else 0.05)
        s.connect()
        s.until(lambda screen: screen.contains("Connect to workstation"), 30, "workstation menu")
        s.type_into("Connect to workstation", "0.0")
        s.press("Enter")
        s.until(lambda screen: screen.contains("SIGN ON") and screen.contains("COPYRIGHT"), 900, "sign-on display")

    def sign_on(self):
        s = self.console
        s.type_into("User ID", "BENCH")
        s.fill_ipl_date_time()
        s.press("Enter")
        self.wait_display(READY, 300)

    def idle(self):
        """Wait until SSP has nothing left to do.  The monitor says so on the
        microcode CSP only after 30 s of guest time, which a step would count."""
        if self.native:
            self.emu.idle(120)

    def rest(self):
        """Before the idle step: wait until the machine rests.  A microcode
        machine up to 0.6.1 never does."""
        if self.native:
            self.emu.idle(120)
            return
        mark = self.emu.mark()
        self.emu.command("wait idle 10")
        self.emu.wait_monitor("wait: guest", timeout=25, after=mark)

    def wait_display(self, text, timeout):
        """Wait for a display with `text`; any SSP message on the way fails."""
        s = self.console

        def look(screen):
            shown = screen.text()
            # The IPL sign-on's "Date not changed", on a disk whose date was
            # never set.
            if "SYS-5519" in shown and "Press Enter to continue" in shown:
                return "continue"
            message = re.search(r"\b[A-Z]{3,4}-\d{4}\b(?=.*Options \()", shown)
            if message is None and text == READY and READY in shown:
                message = re.search(r"\b(?:SYS|RPG|CBL|BAS|SORT)-\d{4}\b", shown)
            if message:
                raise StepFailed("SSP shows message " + message.group(0))
            if text not in shown or "procedure is running" in shown:
                return None
            # The command line is empty again once SSP has taken the command.
            field = self.command_line(screen)
            if text == READY and not self.native and (
                    field is None or screen.field_value(field).strip()):
                return None
            return "shown"

        while s.until(look, timeout, "display %r" % text) == "continue":
            s.press("Enter")

    @staticmethod
    def command_line(screen):
        return next((f for f in screen.input_fields() if f.row >= 20), None)

    def enter(self, text, then=READY, timeout=900):
        """Type a command and wait for the display that ends it."""
        s = self.console
        field = s.until(self.command_line, 60, "command line")
        with s.lock:
            s._type(field, text)
        s.press("Enter")
        self.wait_display(then, timeout)

    def seu(self, member, kind, lines, subtype=None):
        s = self.console
        self.enter("SEU %s,%s,,,%s" % (member, kind, LIBRARY), "Enter or update statement number")
        for number, text in enumerate(lines, 2):
            s.type_at_cursor(text)
            s.press("Enter")
            s.until(lambda screen: screen.contains("%04d.00" % number), 120, "SEU statement %d" % number)
        s.press("F7")
        self.wait_display("END OF JOB OPTION MENU", 120)
        s.type_into("Specify the option you want", "1")
        s.press("Enter")
        self.wait_display("Library member subtype", 120)
        if subtype:
            s.type_into("Library member subtype", subtype)
        s.press("Enter")
        self.wait_display(READY, 120)

    def basic(self, lines):
        """Enter a program at the BASIC prompt and save it."""
        self.enter("BASIC", "BAS-0001")
        for text in lines:
            self.enter(text, text.split(None, 1)[1][:30])
        self.enter("SAVE BNBAS,%s" % LIBRARY, "BAS-4200")
        self.enter("OFF")

    def stop_system(self):
        """Sys Req for console mode, STOP SYSTEM, and Enter until SSP says
        that it has stopped."""
        s = self.console
        s.attention(system_request=True)
        deadline = time.monotonic() + 300
        typed = False
        while time.monotonic() < deadline:
            time.sleep(1)
            if not s.invited.is_set():
                continue
            with s.lock:
                shown = s.screen.text()
            if "5677" in shown:
                return
            if "CONSOLE" in shown and not typed:
                typed = True
                field = next(f for f in s.screen.input_fields() if f.row >= 20)
                with s.lock:
                    s._type(field, "STOP SYSTEM")
            s.press("Enter")
        raise StepFailed("STOP SYSTEM did not complete")

    # -- the printer -------------------------------------------------------------

    def jobs(self):
        return {n for n in os.listdir(self.printed) if n.endswith(".txt")}

    def wait_printed(self, before, pattern, timeout=300):
        """The text of a job printed since `before` with a match of `pattern`.
        The file appears once the job is complete."""
        deadline = time.monotonic() + timeout
        seen = {}
        while time.monotonic() < deadline:
            for name in self.jobs() - before - set(seen):
                with open(os.path.join(self.printed, name), encoding="utf-8", errors="replace") as f:
                    seen[name] = f.read()
                if re.search(pattern, seen[name], re.M):
                    return seen[name]
            time.sleep(0.002)
        raise StepFailed("nothing printed matches %r" % pattern)

    def last_printed(self):
        """When the newest printed job was finished, on the monotonic clock."""
        newest = 0.0
        for name in self.jobs():
            newest = max(newest, os.stat(os.path.join(self.printed, name)).st_mtime)
        return newest - time.time() + time.monotonic()

    def quit(self):
        if self.console is not None:
            self.console.close()
        if self.emu.proc.poll() is None:
            with contextlib.suppress(OSError):
                self.emu.command("stop")
                self.emu.command("quit")
            try:
                self.emu.proc.wait(timeout=120)
            except subprocess.TimeoutExpired:
                with contextlib.suppress(OSError):
                    os.kill(self.pid, signal.SIGKILL)
                self.emu.proc.kill()
                self.emu.proc.wait()
        shutil.rmtree(self.tmp, ignore_errors=True)


# ---- the steps --------------------------------------------------------------------

def step_seu(m):
    m.seu("BNTEXT", "S", ["SIM36 BENCHMARK LINE %02d" % n for n in range(1, SEU_LINES + 1)])


def undo_seu(m):
    m.enter("REMOVE BNTEXT,SOURCE,%s" % LIBRARY)


def compiled(m, command, member):
    before = m.jobs()
    m.enter(command)
    return m.wait_printed(before, r"SYS-3134 I %s\b" % member)


def step_rpg_compile(m):
    compiled(m, "RPGC BNRPG,%s" % LIBRARY, "BNRPG")


def step_cobol_compile(m):
    compiled(m, "COBOLC BNCOB,%s" % LIBRARY, "BNCOB")


def printing(m, command, pattern):
    before = m.jobs()
    m.enter(command)
    return m.wait_printed(before, pattern)


def step_rpg_run(m, label="BNWORK", retain="S"):
    printing(m, "BNPRPG,%s %s,%s" % (LIBRARY, label, retain),
             r"RPG RECORDS +%d KEY SUM +%d\s*$" % (RECORDS, RPG_SUM))


def step_sort(m, label="BNWORK", retain="S"):
    printing(m, "BNPSRT,%s %s,%s" % (LIBRARY, label, retain),
             r"%07d SORTED RECORDS PLACED[\s\S]*SORT-7901" % RECORDS)


def step_cobol_run(m):
    printing(m, "BNPCOB,%s" % LIBRARY,
             r"COBOL RECORDS +%d OUT OF SEQ +0 KEY SUM +%d MIX +%d\s*$" % (RECORDS, RPG_SUM, COBOL_MIX))


def step_basic_run(m):
    text = printing(m, "BASICR BNBAS,%s" % LIBRARY, r"BASIC RECORDS")
    found = re.search(r"BASIC RECORDS +(\d+) +KEYS +(\d+) +ROOTS +([\d.E+]+)", text)
    if (found is None or (int(found.group(1)), int(found.group(2))) != (BASIC_RECORDS, BASIC_SUM)
            or abs(float(found.group(3)) / BASIC_ROOTS - 1) > 1e-3):
        raise StepFailed("the BASIC program printed %r, not %d, %d and about %d" %
                         (found.group(0) if found else "", BASIC_RECORDS, BASIC_SUM, BASIC_ROOTS))


def step_copy(m):
    m.enter("COPYDATA BNBIG,,BNCOPY,,,,T")


def undo_copy(m):
    """Check the copy's record count in the catalog, then delete it."""
    printing(m, "CATALOG BNCOPY,F1", r"^ *BNCOPY +\S+ +S +64 +%d " % COPY_RECORDS)
    m.enter("DELETE BNCOPY,F1")


def step_library(m):
    before = m.jobs()
    m.enter("LISTLIBR DIR,SYSTEM,#LIBRARY")
    m.wait_printed(before, r"NEXT AVAILABLE MEMBER SECTOR")
    before = m.jobs()
    m.enter("LISTLIBR DIR,LOAD,#LIBRARY")
    m.wait_printed(before, r"^\S+ +O +\S")
    m.enter("CONDENSE %s" % LIBRARY)


def step_print(m):
    printing(m, "BNPPRT,%s" % LIBRARY, r"Total records printed - %d\b" % PRINT_RECORDS)


# name, what it does, its action, what follows untimed after each pass
STEPS = [
    ("seu", "enter and save a %d-line member with SEU" % SEU_LINES, step_seu, undo_seu),
    ("rpg-compile", "compile an RPG II program", step_rpg_compile, None),
    ("rpg-run", "run it: arithmetic, write %d records, print" % RECORDS, step_rpg_run, None),
    ("sort", "sort those records on a 5-digit key", step_sort, None),
    ("cobol-compile", "compile a COBOL program", step_cobol_compile, None),
    ("cobol-run", "run it: read %d records, arithmetic, print" % RECORDS, step_cobol_run, None),
    ("copy", "copy a file of %d records" % COPY_RECORDS, step_copy, undo_copy),
    ("library", "list the system library's state and load members, condense a library", step_library, None),
    ("print", "print %d records" % PRINT_RECORDS, step_print, None),
    # Last: up to 0.6.1 each BASIC job leaves the as36 system queue space more
    # fragmented, which slows every step after it.
    ("basic-run", "run a BASIC program: arithmetic, write and read %d records" % BASIC_RECORDS, step_basic_run, None),
]
ALWAYS = ("ipl", "sign-on")
NAMES = list(ALWAYS) + [s[0] for s in STEPS] + ["idle"]
QUICK = ("rpg-compile", "sort", "copy", "idle")
NUMBERS = ("elapsed", "cpu", "script", "msp", "csp", "wsc")


def measured(m, name, action, results, options, undo=None, passes=1):
    """Run `action` `passes` times and store one pass's averages."""
    total = dict.fromkeys(NUMBERS, 0)
    each = []
    helper = None
    if options.during:
        command = options.during.replace("{pid}", str(m.pid)).replace("{step}", name)
        helper = subprocess.Popen(shlex.split(command), stdin=subprocess.DEVNULL)
        time.sleep(1)
        if helper.poll() is not None:
            raise StepFailed("the --during command ended with status %d" % helper.returncode)
    try:
        for _ in range(passes):
            counts = m.instructions() if m.console is not None else [0, 0, 0]   # no machine before IPL
            if m.console is not None:
                m.console.script_seconds = 0.0
                m.console.last_record = time.monotonic()
            cpu, begin = m.processor_seconds(), time.monotonic()
            action(m)
            # What came last, a record or a printed job, and how long ago.
            last = max(m.console.last_record, m.last_printed() if m.jobs() else 0.0, begin)
            seen = time.monotonic()
            if name != "idle":
                m.idle()
            cpu, end = m.processor_seconds() - cpu, time.monotonic()
            after = m.instructions()
            total["elapsed"] += end - begin
            total["cpu"] += cpu
            each.append(cpu)
            total["script"] += m.console.script_seconds + (seen - last if name != "idle" else 0)
            for key, a, b in zip(("msp", "csp", "wsc"), after, counts):
                total[key] += a - b
            if undo is not None:
                undo(m)
                m.idle()
    finally:
        if helper is not None:
            with contextlib.suppress(OSError):
                helper.send_signal(signal.SIGINT)
            helper.wait()
    results[name] = {key: value / passes for key, value in total.items()}
    results[name]["cpu_each_pass"] = each
    print("  %-14s %8.3f s  processor %8.3f s" % (name, results[name]["elapsed"], results[name]["cpu"]), flush=True)


def one_run(options, wanted, passes):
    """One emulator from IPL to quit; returns the results by step."""
    results = {}
    try:
        m = Machine(options, options.volume, "overlay")
    except (StepFailed, TimeoutError, OSError) as e:
        print("FAIL: start: %s" % e)
        return None
    at = "ipl"
    try:
        measured(m, "ipl", Machine.start_ipl, results, options)
        at = "sign-on"
        measured(m, "sign-on", Machine.sign_on, results, options)
        for name, _, action, undo in STEPS:
            if name in wanted:
                at = name
                measured(m, name, action, results, options, undo, passes)
        if "idle" in wanted:
            at = "idle"
            m.rest()
            measured(m, "idle", lambda _: time.sleep(options.idle), results, options)
    except (StepFailed, TimeoutError, LookupError, ValueError, OSError) as e:
        print("FAIL: step %s: %s" % (at, str(e).splitlines()[0] if str(e) else type(e).__name__))
        if m.console is not None and options.show_screen:
            print(m.console.screen.render("the console"))
        return None
    finally:
        m.quit()
    return results


def prepare(options):
    """Make --volume from an installed disk."""
    part = options.volume + ".part"
    subprocess.run(["cp", "--sparse=always", options.prepare, part], check=True)
    os.chmod(part, 0o644)
    try:
        m = Machine(options, part, "writable")
    except (StepFailed, TimeoutError, OSError) as e:
        print("FAIL: start: %s" % e)
        return 1
    started = time.monotonic()
    try:
        def say(text):
            print("prepare: %s (%d s)" % (text, time.monotonic() - started), flush=True)
        say("IPL")
        m.start_ipl()
        m.sign_on()
        m.idle()
        m.enter("BLDLIBR %s,400,20" % LIBRARY)
        say("entering the programs")
        m.seu("BNRPG", "R", RPG)
        say("BNRPG is saved")
        m.seu("BNCOB", "S", COBOL, "33")
        say("BNCOB is saved")
        for member, lines in PROCEDURES.items():
            m.seu(member, "P", lines)
        say("compiling")
        step_rpg_compile(m)
        step_cobol_compile(m)
        say("making the files")
        step_rpg_run(m, "BNDATA", "T")
        step_sort(m, "BNSORT", "T")
        printing(m, "BNPBIG,%s" % LIBRARY, r"%07d SORTED RECORDS PLACED" % COPY_RECORDS)
        if options.basic:
            say("entering the BASIC program")
            m.basic(BASIC)
        say("stopping SSP")
        m.stop_system()
        m.idle()
    except (StepFailed, TimeoutError, LookupError, ValueError) as e:
        print("FAIL: %s" % str(e).splitlines()[0])
        if m.console is not None and options.show_screen:
            print(m.console.screen.render("the console"))
        return 1
    finally:
        m.quit()
    os.chmod(part, 0o444)
    os.replace(part, options.volume)
    print("prepare: %s is ready" % options.volume)
    return 0


# ---- results ----------------------------------------------------------------------

def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def summarise(runs):
    """Median and spread of each step: spread is (largest - smallest) / median."""
    steps = {}
    for name in NAMES:
        if name not in runs[0]:
            continue
        steps[name] = {}
        for key in NUMBERS:
            values = [run[name][key] for run in runs]
            median = statistics.median(values)
            steps[name][key] = median
            steps[name][key + "_spread"] = (max(values) - min(values)) / median if median else 0.0
    return steps


def noisy(numbers):
    """Too short for the processor clock to say much, or too variable."""
    return numbers["cpu_spread"] > 0.05


def total_of(steps, key):
    return sum(numbers[key] for name, numbers in steps.items() if name != "idle")


def table(result):
    micro = result["machine"] == "microcode"
    head = ["step", "elapsed s", "spread", "processor s", "spread", "script s", "M MSP"]
    head += ["M CSP", "M WSC", "M CSP/s"] if micro else ["M MSP/s"]
    rows = [head]
    for name, n in result["steps"].items():
        row = [name + (" *" if noisy(n) else ""), "%.3f" % n["elapsed"], "%.1f%%" % (100 * n["elapsed_spread"]),
               "%.3f" % n["cpu"], "%.1f%%" % (100 * n["cpu_spread"]), "%.3f" % n["script"], "%.3f" % (n["msp"] / 1e6)]
        if micro:
            row += ["%.2f" % (n["csp"] / 1e6), "%.2f" % (n["wsc"] / 1e6)]
        rate = n["csp" if micro else "msp"] / n["cpu"] / 1e6 if n["cpu"] else 0
        rows.append(row + ["%.2f" % rate])
    steps = result["steps"]
    rows.append(["total, no idle", "%.3f" % total_of(steps, "elapsed"), "", "%.3f" % total_of(steps, "cpu"), "",
                 "%.3f" % total_of(steps, "script"), "%.3f" % (total_of(steps, "msp") / 1e6)]
                + (["%.2f" % (total_of(steps, "csp") / 1e6), "%.2f" % (total_of(steps, "wsc") / 1e6), ""]
                   if micro else [""]))
    return layout(rows)


def layout(rows):
    widths = [max(len(row[i]) for row in rows) for i in range(len(rows[0]))]
    lines = ["  ".join(cell.ljust(w) if i == 0 else cell.rjust(w) for i, (cell, w) in enumerate(zip(row, widths)))
             for row in rows]
    lines.insert(1, "-" * len(lines[0]))
    return "\n".join(line.rstrip() for line in lines)


def compare(paths):
    """One table for each machine, a column for each file; the change is
    against the machine's first file."""
    results = []
    for path in paths:
        with open(path) as f:
            results.append(json.load(f))
    for machine in dict.fromkeys(r["machine"] for r in results):
        group = [r for r in results if r["machine"] == machine]
        first = group[0]
        for other in group[1:]:
            for key in ("workload", "volume_sha256", "passes", "idle_seconds", "host"):
                if other[key] != first[key]:
                    print("warning: %s and %s differ in %s" % (first["label"], other["label"], key))
        for key, title in (("cpu", "processor seconds"), ("elapsed", "elapsed seconds")):
            print("\n%s, %s (median of %s runs)" %
                  (machine, title, ", ".join(str(len(r["runs"])) for r in group)))
            rows = [["step"] + [c for r in group for c in ([r["label"]] if r is first else [r["label"], "change"])]]
            names = [n for n in NAMES if all(n in r["steps"] for r in group)]
            for name in names + ["total, no idle"]:
                def value(r):
                    return (r["steps"][name][key] if name in r["steps"] else
                            sum(r["steps"][n][key] for n in names if n != "idle"))
                mark = " *" if name in names and any(noisy(r["steps"][name]) for r in group) else ""
                row = [name + mark]
                for r in group:
                    row.append("%.3f" % value(r))
                    if r is not first:
                        row.append("%+.1f%%" % (100 * (value(r) / value(first) - 1)) if value(first) else "")
                rows.append(row)
            print(layout(rows))
        if machine == "microcode" and all("idle" in r["steps"] for r in group):
            print("\nmicrocode, idle: " + ", ".join(
                "%s %.1f M CSP instructions/s" % (r["label"], r["steps"]["idle"]["csp"] / r["steps"]["idle"]["cpu"] / 1e6)
                for r in group))
    print("\n* processor time varies by more than 5% between runs")
    return 0


def host_name():
    with contextlib.suppress(OSError):
        with open("/proc/cpuinfo") as f:
            for line in f:
                if line.startswith("model name"):
                    return line.split(":", 1)[1].strip()
    return "unknown"


def run(options):
    wanted = (options.steps.split(",") if options.steps else
              list(QUICK) if options.quick else [n for n in NAMES if n not in ALWAYS])
    unknown = [n for n in wanted if n not in NAMES]
    if unknown:
        sys.exit("benchmark: unknown step %s; the steps are %s" % (", ".join(unknown), ", ".join(NAMES)))
    left_out = []
    if not options.basic and "basic-run" in wanted:
        wanted.remove("basic-run")
        left_out.append("basic-run")
        print("basic-run is left out: the disk has no BASIC")
    passes = options.passes or (1 if options.quick else 2 if options.machine == "microcode" else 3)
    runs, loads = [], []
    with open(options.lock, "a") as lock:
        for number in range(1, options.repeat + 1):
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except OSError:
                print("waiting for the lock %s" % options.lock, flush=True)
                fcntl.flock(lock, fcntl.LOCK_EX)
            print("run %d of %d, %s" % (number, options.repeat, options.machine), flush=True)
            loads.append(os.getloadavg()[0])
            try:
                results = one_run(options, wanted, passes)
            finally:
                fcntl.flock(lock, fcntl.LOCK_UN)
            if results is None:
                return 1
            runs.append(results)
    version = subprocess.run([options.sim36, "--version"], stdout=subprocess.PIPE, universal_newlines=True)
    result = {"label": options.label or os.path.basename(options.sim36), "machine": options.machine,
              "workload": WORKLOAD, "sim36": os.path.abspath(options.sim36), "sim36_sha256": digest(options.sim36),
              "version": version.stdout.strip(), "volume": os.path.abspath(options.volume),
              "volume_sha256": digest(options.volume), "host": host_name(), "prefix": options.prefix,
              "passes": passes, "load_before": loads, "idle_seconds": options.idle, "left_out": left_out,
              "when": time.strftime("%Y-%m-%dT%H:%M:%S%z"), "steps": summarise(runs), "runs": runs}
    print("\n%s on %s: median of %d runs, %d passes a run" %
          (result["label"], options.machine, len(runs), passes))
    print(table(result))
    if any(noisy(n) for n in result["steps"].values()):
        print("* processor time varies by more than 5% between runs")
    if options.json:
        with open(options.json, "w") as f:
            json.dump(result, f, indent=1)
            f.write("\n")
    return 0


def main():
    cache = os.path.join(os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"), "sim36", "downloads")
    parser = argparse.ArgumentParser(
        description="Time SIM/36 on compiles, runs, sorting, copying, listing and printing under SSP.",
        epilog="Timed runs must not overlap: each run holds an exclusive lock on the --lock file. Take the same "
               "lock (flock FILE command) around anything else that is timed on this host. Steps: " + ", ".join(NAMES))
    parser.add_argument("--compare", nargs="+", metavar="JSON", help="print one table from several results")
    parser.add_argument("--prepare", metavar="INSTALLED", help="make --volume from a disk autoinstall built")
    parser.add_argument("--machine", choices=("as36", "microcode"), help="the control storage processor")
    parser.add_argument("--volume", help="the prepared disk")
    parser.add_argument("--sim36", default=sim36env.exe(), help="the emulator (default: $SIM36)")
    parser.add_argument("--firmware", default=os.environ.get("SIM36_FIRMWARE_5362", os.path.join(cache, "8264791.bin")),
                        help="the 5362 IPL ROS (default: $SIM36_FIRMWARE_5362, else autoinstall's copy)")
    parser.add_argument("--repeat", type=int, default=3, metavar="N", help="runs, each a new emulator (default 3)")
    parser.add_argument("--passes", type=int, default=0, metavar="N",
                        help="times each step is done in a run (default: as36 3, microcode 2, --quick 1)")
    parser.add_argument("--quick", action="store_true", help="only %s, idle for 5 s" % ", ".join(QUICK[:-1]))
    parser.add_argument("--steps", metavar="A,B", help="only these steps, after ipl and sign-on")
    parser.add_argument("--idle", type=float, metavar="S", help="length of the idle step (default 30, --quick 5)")
    parser.add_argument("--prefix", default="", metavar="CMD", help="command that starts the emulator, "
                        "such as 'perf stat -o stat.txt'")
    parser.add_argument("--during", default="", metavar="CMD", help="command to run during each step and interrupt at "
                        "its end, such as 'perf record -o {step}.data -p {pid}'")
    parser.add_argument("--label", help="the column title in --compare (default: the emulator's file name)")
    parser.add_argument("--json", metavar="OUT", help="write the results here")
    parser.add_argument("--lock", default=os.environ.get("SIM36_BENCH_LOCK",
                                                         os.path.join(tempfile.gettempdir(), "sim36-bench.lock")))
    parser.add_argument("--show-screen", action="store_true", help="print the console when a step fails")
    options = parser.parse_args()
    if options.compare:
        return compare(options.compare)
    if not options.machine or not options.volume:
        parser.error("--machine and --volume are required")
    if options.idle is None:
        options.idle = 5.0 if options.quick else 30.0
    options.sim36 = os.path.abspath(options.sim36)
    needed = [options.sim36, options.prepare or options.volume] + ([options.firmware] if options.machine != "as36" else [])
    for path in needed:
        if not os.path.isfile(path):
            sys.exit("benchmark: no file %s" % path)
    options.basic = options.machine == "as36"
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))
    return prepare(options) if options.prepare else run(options)


if __name__ == "__main__":
    sys.exit(main())
