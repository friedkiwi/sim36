#!/usr/bin/env python3
"""The licensed programs on the licensed SSP 7.5 volume, driven as an operator
drives them: a regression gate for the programs that took emulator work.

Run by test/ssp75-lpp-regression.sh (the ctest gate ssp75_lpp_regression,
labels volume and lpp75).  It needs SIM36_VOLUME, the licensed SSP 7.5 volume,
attached as an overlay so nothing reaches the image; without it, or on an
autoinstall volume, it exits 77.  Every program and every line of text it
enters is our own.

The machine: the console at 0.0, the system printer at 0.1 (SSP 7.5's own
configuration) printing to text files in the gate's folder, and a display
at 0.2 (W3) on the multiplexer at S36_PORT_BASE (default 2300).

  W3   SEU      BLDLIBR SIM36LIB; SEU enters an RPG II member HELLO and a
                source member SIM36TXT, then opens SIM36TXT again, adds a
                statement and saves it
       RPG II   RPGC compiles HELLO (the listing reaches the printer and says
                the load member was cataloged); OCL loads and runs it
       POP      the member list of SIM36LIB, Browse of SIM36TXT (with the
                statement SEU added), the full screen editor on HELLO and
                its source replacement options
       BASIC    an interactive program run, then a program SAVEd to SIM36LIB,
                LOADed back and run again
       COBOL    SEU enters a COBOL member, COBOLC compiles it, OCL runs it
       Query/36, IDDU, SDA, DFU, WSU   their first panels, then left
  W1   DW/36    Work with documents: a new document SIM36DOC with a line of
                our text, saved, then revised: the editor shows the line
  W3   DW/36 print: TEXTDOC PRINT with the print options naming the system
                printer W2; the printed job holds the document's line
  W3   DW/36 folder sharing: option 6 (Print) inside Work with documents;
                the print job opens the folder W3 still has open and stops
                at TXT-0802 (printer P1 not supported), never at TXT-0019
                (folder in use); the job is then cancelled

DW/36 runs on the console because its editor is a 5250 text (WP mode)
screen, which SIM/36's console decodes and a TN5250 client does not.  The
console has no TN5250 client: it is driven through the monitor's
`put console` and `send console`, and what it shows is read from the `console: PUT` lines
the monitor prints, never stored.

Only SIM/36 progress lines and the check results are printed; a failing
check prints the screen it failed on, nothing else from the guest.

  S36_LPP_ECHO=1   echo the monitor transcript (local debugging only)
"""
import os
import re
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import sim36env  # noqa: E402
import s36signon  # noqa: E402
from e2e_machine import Checks  # noqa: E402
from gate_content import Operator  # noqa: E402

READY = "Ready for option number or command"
LIBRARY = "SIM36LIB"
DOCUMENT = "SIM36DOC"
DOC_TEXT = "SIM36 REGRESSION TEXT LINE ONE"
SEU_LINES = ("SIM36 SEU LINE ONE", "SIM36 SEU LINE TWO")
# The COBOL member autoinstall's --check compiles (src/Install/Releases.cpp,
# addCobolCheck): SEU has no COBOL member type, so it is a source member of
# subtype 33 (COB).
COBOL = ("       IDENTIFICATION DIVISION.", "       PROGRAM-ID. HELLOC.", "       ENVIRONMENT DIVISION.",
         "       CONFIGURATION SECTION.", "       SOURCE-COMPUTER. IBM-S36.", "       OBJECT-COMPUTER. IBM-S36.",
         "       DATA DIVISION.", "       PROCEDURE DIVISION.", "       MAIN-PARA.", "           STOP RUN.")
BASIC_PROGRAM = os.path.join(HERE, "basic-acceptance-lines.txt")
SQUARES = ("10 S=0", "20 FOR I=1 TO 10", "30 S=S+I*I", "40 NEXT I", '50 PRINT "SQUARES";S', "60 END")

# Checks that fail on the baseline for a reason recorded here: the check's
# name -> (the text its failure must contain, the reason).  Failing that way
# it reports KNOWN FAILURE and does not fail the gate; failing any other way
# is a FAIL; passing reports KNOWN FAILURE FIXED, and the entry should then
# be removed.
KNOWN_FAILURES = {}


class GateFailure(Exception):
    pass


class Gate(object):
    def __init__(self):
        path, release = sim36env.gate_volume()
        if release != "licensed" or not path or not os.path.isfile(path):
            print("SKIP: this gate needs the licensed SSP 7.5 volume (set SIM36_VOLUME; "
                  "SIM36_VOLUME_SOURCE=licensed)")
            sys.exit(77)
        self.volume = sim36env.monitor_path(path)
        self.tmp = tempfile.mkdtemp(prefix="sim36-lpp75-")
        self.printed = os.path.join(self.tmp, "printer")
        os.mkdir(self.printed)
        base = s36signon.port_base()
        config = os.path.join(self.tmp, "machine.sim")
        with open(config, "w") as f:
            f.write("\n".join([
                "attach disk0 %s overlay" % self.volume,
                "set terminal multiplex listen 127.0.0.1:%d" % base,
                "set station 0.0 role console",
                "set station 0.1 role printer",
                "set station 0.1 output txtout %s" % sim36env.monitor_path(self.printed),
                "set station 0.2 role display",
                "set station 0.2 listen 127.0.0.1:%d" % (base + 2),
            ]) + "\n")
        self.emu = s36signon.Emulator(argv=[sim36env.exe(), "-c", config],
                                      echo=os.environ.get("S36_LPP_ECHO") == "1")
        self.w3 = None
        self.op = None
        self.console_mark0 = 0
        self.checks = Checks()
        self.started = time.time()

    # -- progress and checks ---------------------------------------------------
    def progress(self, text):
        print("ssp75: %s (%d s)" % (text, time.time() - self.started), flush=True)

    def check(self, name, ok, detail=""):
        known = KNOWN_FAILURES.get(name)
        if known is None or (not ok and known[0] not in detail):
            return self.checks(name, ok, detail)
        if ok:
            print("  %-62s KNOWN FAILURE FIXED (remove it from KNOWN_FAILURES)" % name, flush=True)
        else:
            print("  %-62s KNOWN FAILURE  (%s)" % (name, known[1]), flush=True)
        return ok

    def step(self, name, body, console=False):
        """Run one check's steps; a GateFailure or timeout fails that check
        and prints the screen it stopped on."""
        try:
            body()
        except (GateFailure, TimeoutError, LookupError, AssertionError, ValueError) as e:
            detail = str(e).splitlines()[0] if str(e) else type(e).__name__
            self.check(name, False, detail)
            if name not in KNOWN_FAILURES or KNOWN_FAILURES[name][0] not in detail:
                self.show_screens(console)
            self.recover()
            return False
        self.check(name, True)
        return True

    def show_screens(self, console=True):
        if self.w3 is not None:
            print(self.w3.screen.render("W3 when the check failed"), flush=True)
        if console:
            with self.emu.changed:
                clear = max((n for n, line in enumerate(self.emu.transcript) if line.startswith("console: CLEAR")),
                            default=0)
            print("W1 (console) when the check failed:\n%s" % self.console_render(clear), flush=True)

    def recover(self):
        """After a failed check: back to the command display on W3 if it can
        (Cmd7 ends most programs; SEU's END OF JOB menu ends with option 5,
        the member not replaced; BASIC ends with OFF)."""
        if self.w3 is None:
            return
        for _ in range(6):
            try:
                screen = self.op.screen()
                if READY in screen:
                    return
                if "END OF JOB OPTION MENU" in screen:
                    self.w3.type_into("Specify the option you want", "5")
                    self.w3.press("Enter", wait_invite=5)
                elif "BAS-" in screen:
                    self.op.type_at_cursor("OFF")
                    self.w3.press("Enter", wait_invite=5)
                else:
                    self.w3.press("F7", wait_invite=5)
            except (TimeoutError, LookupError, ValueError):
                pass

    # -- W3 helpers ------------------------------------------------------------
    def screen(self):
        return self.op.screen()

    def expect(self, text, timeout=120):
        try:
            return self.op.wait_for(text, timeout)
        except TimeoutError:
            raise GateFailure("W3 never showed %r" % text)

    def enter(self, line, wait=None, timeout=300):
        self.op.type_at_cursor(line)
        self.w3.press("Enter")
        if wait:
            return self.expect(wait, timeout)
        return None

    def command(self, line, timeout=300):
        """A command at the command line that ends back at the command display
        with no SSP message."""
        message, screen = self.op.run(line, timeout=timeout)
        if message is not None:
            raise GateFailure("%s ended with %s" % (line, message))
        return screen

    def key(self, name, wait=None, timeout=120):
        self.op.press(name)
        if wait:
            return self.expect(wait, timeout)
        return None

    def find(self, pattern):
        """(row, col) of the first match of `pattern` on W3, 1-based."""
        with self.w3.lock:
            lines = self.w3.screen.text().splitlines()
        for row, line in enumerate(lines, start=1):
            m = re.search(pattern, line)
            if m:
                return row, m.start() + 1
        raise GateFailure("W3 shows no %r" % pattern)

    # -- console helpers ---------------------------------------------------------
    def console_render(self, after):
        """What the console painted since transcript mark `after`, laid on a
        blank 24x80 screen (only for searching, and for a failure report)."""
        rows = [[" "] * 80 for _ in range(24)]
        for line in self.emu.text(after).splitlines():
            m = re.match(r"console: PUT (\d+),(\d+) '(.*)'$", line)
            if not m:
                continue
            r, c = int(m.group(1)), int(m.group(2))
            for i, ch in enumerate(m.group(3)):
                if 1 <= r <= 24 and 0 <= c - 1 + i < 80:
                    rows[r - 1][c - 1 + i] = ch
        return "\n".join("".join(row).rstrip() for row in rows)

    def console_wait(self, text, after, timeout=120):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if text in self.console_render(after):
                self.emu.idle(30)
                return
            time.sleep(0.25)
        raise GateFailure("W1 never showed %r" % text)

    def console_fields(self):
        return self.emu._console_fields()

    def console_put(self, row, col, text):
        self.emu.command("put console %d %d %s" % (row, col, text))

    def console_send(self, key, wait=None, timeout=120):
        self.emu.idle(30)
        mark = self.emu.mark()
        self.emu.command("send console %s" % key)
        if wait:
            self.console_wait(wait, mark, timeout)
        return mark

    def console_command(self, line, wait, timeout=300):
        """Type `line` on the console's command line (its first input field
        on rows 20-24) and wait for `wait`."""
        self.emu.idle(30)
        field = next(((r, c) for r, c, _ in self.console_fields() if r >= 20), None)
        if field is None:
            raise GateFailure("W1 has no command line")
        self.console_put(field[0], field[1], line)
        mark = self.console_send("Enter", wait, timeout)
        if wait is None:
            self.emu.idle(30)
        return mark

    def console_field(self, row, col, text):
        """Type into the console's field at row,col once the panel defines it."""
        deadline = time.time() + 60
        while time.time() < deadline:
            if any(r == row and c == col for r, c, _ in self.console_fields()):
                self.console_put(row, col, text)
                return
            time.sleep(0.5)
        raise GateFailure("W1 has no input field at %d,%d" % (row, col))

    # -- the checks ------------------------------------------------------------
    def sign_on(self):
        self.progress("IPL from the SSP 7.5 volume")
        self.console_mark0 = self.emu.ipl(idle=120)
        self.emu.console_ipl_sign_on("SIM36", after=self.console_mark0)
        self.w3 = s36signon.connect("0.2", name="W3")
        s36signon.sign_on(self.w3, "SIM36", self.emu, timeout=180)
        self.op = Operator(self.w3, self.emu.idle)
        self.expect(READY)

    def seu(self):
        self.progress("SEU")
        self.command("BLDLIBR %s,40,4" % LIBRARY)
        h = "%5sH%68sHELLO" % ("", "")
        c = "%5sC%21sSETON%21sLR" % ("", "", "")
        self.op.seu("HELLO", "R", LIBRARY, (h, c))
        self.op.seu("SIM36TXT", "S", LIBRARY, (SEU_LINES[0],))
        # Open the source member again: statement 2 goes on the end, and the
        # member is saved.
        self.enter("SEU SIM36TXT,S,,,%s" % LIBRARY, "Enter or update statement number", 300)
        if SEU_LINES[0] not in self.screen():
            raise GateFailure("SEU does not show the member's statement")
        self.enter("2", "0002.00", 60)
        self.op.type_at_cursor(SEU_LINES[1])
        self.w3.press("Enter")
        self.expect("0003.00", 60)
        self.key("F7", "END OF JOB OPTION MENU", 60)
        self.w3.type_into("Specify the option you want", "1")
        self.w3.press("Enter")
        self.expect("Library member subtype", 60)
        self.w3.press("Enter")
        self.expect(READY, 120)

    def rpg(self):
        self.progress("RPG II")
        before = len(os.listdir(self.printed))
        self.command("RPGC HELLO,%s" % LIBRARY, timeout=600)
        listing = self.wait_printed(lambda text: "SYS-3134" in text, before, 120)
        if listing is None:
            raise GateFailure("the RPGC listing never said SYS-3134 (load member cataloged)")
        self.op.type_at_cursor("// LOAD HELLO,%s" % LIBRARY)
        self.w3.press("Enter")
        self.op.run("// RUN", timeout=300)
        if "SYS-" in self.screen():
            raise GateFailure("HELLO ended with a message")
        self.expect(READY)

    def cobol(self):
        self.progress("COBOL")
        self.enter("SEU HELLOC,S,,,%s" % LIBRARY, "Enter or update statement number", 300)
        for number, line in enumerate(COBOL, start=2):
            self.op.type_at_cursor(line)
            self.w3.press("Enter")
            self.expect("%04d.00" % number, 60)
        self.key("F7", "END OF JOB OPTION MENU", 60)
        self.w3.type_into("Specify the option you want", "1")
        self.w3.press("Enter")
        self.expect("Library member subtype", 60)
        self.w3.type_into("Library member subtype", "33")
        self.w3.press("Enter")
        self.expect(READY, 120)
        before = len(os.listdir(self.printed))
        self.command("COBOLC HELLOC,%s" % LIBRARY, timeout=600)
        listing = self.wait_printed(lambda text: "SYS-3134" in text and "HELLOC" in text, before, 120)
        if listing is None:
            raise GateFailure("the COBOLC listing never said SYS-3134 (load member cataloged)")
        self.op.type_at_cursor("// LOAD HELLOC,%s" % LIBRARY)
        self.w3.press("Enter")
        self.op.run("// RUN", timeout=300)
        if "SYS-" in self.screen():
            raise GateFailure("HELLOC ended with a message")
        self.expect(READY)

    def pop(self):
        self.progress("POP")
        self.enter("POP", "P R O D U C T I V I T Y", 300)
        self.enter("3", "Enter name of library to be displayed", 120)
        self.enter(LIBRARY, "Libr %s" % LIBRARY, 120)
        screen = self.screen()
        for member in (r"HELLO\s+S", r"HELLO\s+O", r"SIM36TXT\s+S"):
            if not re.search(member, screen):
                raise GateFailure("the member list shows no %s" % member.replace(r"\s+", " "))
        row, col = self.find(r"SIM36TXT\s+S")
        self.w3.type_at(row, col - 2, "B")
        self.w3.press("Enter")
        self.expect("END OF LIBRARY MEMBER", 120)
        if SEU_LINES[1] not in self.screen():
            raise GateFailure("Browse does not show the statement SEU added")
        self.key("F7", "Libr %s" % LIBRARY, 60)
        row, col = self.find(r"HELLO\s+S")
        self.w3.type_at(row, col - 2, "E")
        self.w3.press("Enter")
        self.expect("END OF DATA", 120)
        if "SETON" not in self.screen():
            raise GateFailure("the full screen editor does not show the member")
        self.key("F7", "Source Replacement Options", 60)
        # Enter replaces the member; POP then offers RPGC for it, which Cmd3
        # declines.
        self.key("Enter", "RPGC PROCEDURE", 120)
        self.key("F3", "Libr %s" % LIBRARY, 120)
        self.key("F7", "P R O D U C T I V I T Y", 60)
        self.key("F3", READY, 60)

    def basic(self):
        self.progress("BASIC")
        self.enter("BASIC", "BAS-0001", 300)
        with open(BASIC_PROGRAM) as f:
            lines = [line.rstrip("\n") for line in f if line.strip()]
        for line in lines:
            self.op.type_at_cursor(line)
            self.w3.press("Enter")
            self.op.screen()
        self.expect("BAS-5033", 120)
        output = [line.strip() for line in self.screen().splitlines()]
        if "HELLO FROM BASIC" not in output or "BRANCH FAILED" in output:
            raise GateFailure("the program did not print HELLO FROM BASIC and take the branch")
        for line in ("NEW",) + SQUARES + ("RUN",):
            self.op.type_at_cursor(line)
            self.w3.press("Enter")
            self.op.screen()
        self.expect("SQUARES 385", 120)
        self.enter("SAVE SIM36BAS,%s" % LIBRARY, "BAS-4200", 120)
        runs = self.screen().count("SQUARES 385")
        for line in ("NEW", "LOAD SIM36BAS,%s" % LIBRARY, "RUN"):
            self.op.type_at_cursor(line)
            self.w3.press("Enter")
            self.op.screen()
        deadline = time.time() + 120
        while self.screen().count("SQUARES 385") <= runs:
            if time.time() > deadline:
                raise GateFailure("SIM36BAS, loaded back, did not print SQUARES 385")
        self.enter("OFF", READY, 120)

    def first_panel(self, command, panel, leave="F7"):
        def body():
            self.progress(command)
            self.enter(command, panel, 300)
            self.key(leave, READY, 120)
        return body

    def displaywrite(self):
        self.progress("DisplayWrite/36 on the console")
        # The console's SIGN ON: the input field on the User ID line.
        self.console_wait("User ID", self.console_mark0, 120)
        rows = self.console_render(self.console_mark0).splitlines()
        row = next((n for n, line in enumerate(rows, start=1) if "User ID" in line), None)
        user = next(((r, c) for r, c, _ in self.console_fields() if r == row), None)
        if user is None:
            raise GateFailure("W1 shows no SIGN ON")
        self.console_put(user[0], user[1], "SIM36DW")
        self.console_send("Enter", READY, 180)
        self.console_command("HELP TEXT", "Use DisplayWrite/36 (DW/36)")
        self.console_command("1", "WORK WITH DOCUMENTS")
        self.console_field(4, 24, "1")
        self.console_field(6, 24, DOCUMENT)
        self.console_send("Enter", "CREATE DOCUMENT DESCRIPTION", 300)
        self.console_field(6, 30, "SIM36 GATE DOCUMENT")
        # The editor is the text (WP mode) screen; its first column holds
        # the line's attribute, the text starts in column 2.
        self.console_send("Enter", "7=End/Save", 300)
        self.console_put(3, 2, DOC_TEXT)
        self.console_send("Enter", DOC_TEXT, 120)
        self.console_send("PF7", "END A DOCUMENT", 120)
        self.console_send("Enter", "WORK WITH DOCUMENTS", 300)
        self.console_field(4, 24, "2")
        self.console_field(6, 24, DOCUMENT)
        mark = self.console_send("Enter", "7=End/Save", 300)
        if DOC_TEXT not in self.console_render(mark):
            raise GateFailure("the revised document does not show its line")
        self.console_send("PF7", "END A DOCUMENT", 120)
        self.console_field(6, 36, "2")
        self.console_send("Enter", "WORK WITH DOCUMENTS", 300)
        self.console_send("PF7", READY, 120)

    def displaywrite_print(self):
        self.progress("DisplayWrite/36 print")
        before = len(os.listdir(self.printed))
        mark = self.emu.mark()
        # The job queue starts the print job at once, while the submitting
        # procedure may still have the folder open.
        # The volume's DW/36 profile sends documents to printer P1; this
        # machine's only printer is the system printer W2 (0.1), so the
        # print options name it instead.
        self.enter("TEXTDOC PRINT,%s,TXTSIM36,OPTIONS" % DOCUMENT, "PRINT OPTIONS", 300)
        row, col = self.find(r"\bP1\b")
        self.w3.type_at(row, col, "W2")
        self.w3.press("Enter")
        self.expect(READY, 300)
        message = re.search(r"(SYS|TXT)-\d{4}", self.screen())
        if message:
            raise GateFailure("TEXTDOC PRINT ended with %s" % message.group(0))
        printed = self.wait_printed(lambda text: DOC_TEXT in text, before, 180)
        if printed is None:
            raise GateFailure("the document never reached the printer")
        self.emu.idle(30)
        if "MESSAGE WAITING ON" in self.emu.text(mark):
            raise GateFailure("the print job left a message for W1")

    def displaywrite_shared_folder(self):
        """Print from inside Work with documents: the print job opens the
        folder that W3's DW/36 session still has open.  Option 6 uses the
        profile's printer P1, which this machine lacks, so the job gets past
        the folder and stops at TXT-0802 (printer not supported); a job
        that cannot share the folder stops first at TXT-0019 (folder in
        use).  The job's message is read from the history file and the job
        cancelled (option 3 on W1), so nothing is left waiting."""
        self.progress("DisplayWrite/36 folder sharing")
        mark = self.emu.mark()
        self.enter("TEXTDOC", "WORK WITH DOCUMENTS", 300)
        self.w3.type_into("Option", "6")
        self.w3.type_into("Document name", DOCUMENT)
        self.w3.press("Enter")
        self.expect("TXT-0883", 120)          # placed on the job queue
        deadline = time.time() + 180
        while "MESSAGE WAITING ON" not in self.emu.text(mark):
            if time.time() > deadline:
                raise GateFailure("the print job left no message")
            time.sleep(1)
        # Leave DW/36, then read the job's message from the history file.
        # DW/36 tells W3's user when the print is scheduled (a message
        # display that Enter clears), which can arrive before or after Cmd7.
        self.dismiss_message_display()
        self.op.press("F7")
        deadline = time.time() + 120
        while READY not in self.screen():
            if time.time() > deadline:
                raise GateFailure("W3 never got back to the command display")
            self.dismiss_message_display()
        self.dismiss_message_display()
        self.enter("HISTORY CRT,ALL", "HISTORY", 300)
        self.expect("NO MORE ENTRIES IN HISTORY FILE", 120)
        history = self.screen()
        self.key("F7", READY, 120)
        cancelled = self.cancel_message(mark)
        if "TXT-0019" in history:
            raise GateFailure("the print job stopped at TXT-0019: the folder was in use")
        if "TXT-0802" not in history:
            raise GateFailure("the history file shows no TXT-0802 for the print job")
        if not cancelled:
            raise GateFailure("the print job's message could not be answered")

    def dismiss_message_display(self):
        while "Message Display" in self.screen() and "Press Enter to continue" in self.screen():
            self.w3.press("Enter")

    def cancel_message(self, mark):
        """Answer the job's message on W1 with option 3 (cancel the job):
        Sys Req, then Enter, shows console mode with the message; its reply
        ID with option 3 asks for the option once more; Sys Req and Enter
        leave console mode.  True once SSP says the reply was taken."""
        self.emu.idle(30)
        self.emu.command("send console sysreq")
        self.console_send("Enter")
        self.console_wait("Options (", mark, 60)
        text = self.console_render(mark)
        ident = re.search(r"^ ?(\d\d)\s+TXT-\d{4}", text, re.M)
        if not ident:
            return False
        panel = self.console_command("%s 3" % ident.group(1), "Option:", 60)
        rows = self.console_render(panel).splitlines()
        row = next((n for n, line in enumerate(rows, start=1) if "Option:" in line), None)
        field = next(((r, c) for r, c, _ in self.console_fields() if r == row), None)
        if field is None:
            return False
        reply = self.emu.mark()
        self.console_put(field[0], field[1], "3")
        self.console_send("Enter", "command successful", 60)
        self.emu.command("send console sysreq")
        self.console_send("Enter")
        return "MESSAGE WAITING OFF" in self.emu.text(reply) or "command successful" in self.console_render(reply)

    def wait_printed(self, test, before, timeout):
        deadline = time.time() + timeout
        while True:
            names = sorted(n for n in os.listdir(self.printed) if n.endswith(".txt"))
            for name in names[before:]:
                with open(os.path.join(self.printed, name), encoding="utf-8", errors="replace") as f:
                    if test(f.read()):
                        return name
            if time.time() >= deadline:
                return None
            time.sleep(1)

    def run(self):
        try:
            try:
                self.sign_on()
            except (TimeoutError, LookupError, GateFailure) as e:
                self.check("SSP 7.5 IPLs and W3 signs on", False, str(e).splitlines()[0])
                self.show_screens()
                return self.checks.summary()
            self.check("SSP 7.5 IPLs and W3 signs on", True)
            seu_ok = self.step("SEU enters members, reopens one, adds a statement, saves it", self.seu)
            if seu_ok:
                self.step("RPG II compiles the member (SYS-3134), OCL loads and runs it", self.rpg)
                self.step("COBOL compiles a member (SYS-3134), OCL loads and runs it", self.cobol)
                self.step("POP lists the library, browses and edits the member", self.pop)
            self.step("BASIC runs a program, SAVEs, LOADs and runs it again", self.basic)
            self.step("Query/36 shows WORK WITH QUERIES", self.first_panel("QRY", "WORK WITH QUERIES"))
            self.step("IDDU shows SELECT DEFINITION TYPE", self.first_panel("IDDUDFN", "SELECT DEFINITION TYPE"))
            self.step("SDA shows SDA MAIN OPTIONS", self.first_panel("SDA", "SDA MAIN OPTIONS"))
            self.step("DFU shows its menu", self.first_panel("DFU", "Data file utility"))
            self.step("WSU shows its procedure prompt", self.first_panel("WSU", "WSU PROCEDURE", "F3"))
            dw_ok = self.step("DW/36 creates, saves and revises a document on the console", self.displaywrite,
                              console=True)
            if dw_ok:
                self.step("DW/36 prints the document on the system printer W2", self.displaywrite_print,
                          console=True)
                self.step("DW/36 print job shares the folder Work with documents has open",
                          self.displaywrite_shared_folder, console=True)
            self.progress("done")
            return self.checks.summary()
        finally:
            if self.w3 is not None:
                self.w3.close()
            self.emu.quit()
            shutil.rmtree(self.tmp, ignore_errors=True)


def main():
    if not os.path.exists(sim36env.exe()):
        print("SKIP: no sim36 executable at %s (set SIM36)" % sim36env.exe())
        return 77
    return Gate().run()


if __name__ == "__main__":
    sys.exit(main())
