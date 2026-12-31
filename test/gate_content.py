"""Content a volume gate makes on the guest for itself.

A volume fresh from autoinstall has SSP and the licensed programs but no user
content: no user library, no procedure of the user's own, no data file.  The
gates that need some make it here, through SSP's own commands on a signed-on
display station, the way `autoinstall --check` makes its SEU member
(src/Install/Releases.cpp, addProgramChecks).  The text is our own.  The
volume is attached overlay, so nothing reaches the image.

    BLDLIBR SIM36LIB,20                     a library
    SEU SIM36SRC,S,,,SIM36LIB               a source member (two lines)
    SEU SIM36PRC,P,,,SIM36LIB               a procedure member (a comment)
    FROMLIBR SIM36SRC,SOURCE,SIM36FIL,F1,,,SIM36LIB
                                            a disk file holding the member

The same steps run on any SSP volume, the licensed SSP 7.5 one included.
"""

import time

LIBRARY = "SIM36LIB"
SOURCE = "SIM36SRC"
PROCEDURE = "SIM36PRC"
FILE = "SIM36FIL"
SOURCE_LINES = ("SIM36 GATE SOURCE LINE ONE", "SIM36 GATE SOURCE LINE TWO")
PROCEDURE_LINES = ("* SIM36 GATE PROCEDURE",)
READY = "Ready for option number or command"


class Operator:
    """Types commands on one signed-on display station and waits for them.

    `idle(seconds)` must wait for the monitor's `wait idle`; the screen is
    read only once the guest is idle and the station has settled, so a
    command is never typed into a panel that is still being written.
    """

    def __init__(self, session, idle):
        self.session = session
        self.idle = idle

    def screen(self):
        self.idle(30)
        self.session.settle(0.5, 5)
        return self.session.screen.text()

    def type_at_cursor(self, text):
        """Type into the input field at the cursor, or the next one after it
        (InstallEngine::typeAtCursor)."""
        self.screen()
        s = self.session
        with s.lock:
            row, col = s.screen.cursor
            fields = list(s.screen.input_fields())
            target = next((f for f in fields if f.row == row and f.col <= col < f.col + f.length), None)
            if target is None:
                target = next((f for f in fields if f.row > row or (f.row == row and f.col >= col)), None)
            if target is None:
                raise LookupError("%s has no input field at or after the cursor\n%s" %
                                  (s.name, s.screen.text()))
            s._type(target, text)

    def press(self, key="Enter"):
        self.screen()
        self.session.press(key)

    def enter(self, timeout=300):
        """Press Enter and wait until SSP has taken the input.  The keyboard
        stays locked from the Enter until the host sends its next read; until
        then the screen is the one from before the Enter ('wait idle' can
        answer before the guest has seen the key).  False on a timeout."""
        self.session.press("Enter")
        try:
            return self.session.wait_for_invite(timeout)
        except TimeoutError:
            return False

    def wait_for(self, text, timeout=120):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if text in self.screen():
                return self.session.screen.text()
        raise TimeoutError("%s: %r never appeared\n%s" % (self.session.name, text, self.session.screen.text()))

    def run(self, line, answers=None, timeout=300):
        """Type a command and wait for its end.  Messages named in `answers`
        (id -> option) are answered; any other SYS- message is the result.
        Returns (message or None or "TIMEOUT", screen)."""
        answers = dict(answers or {})
        self.type_at_cursor(line)
        deadline = time.time() + timeout
        if not self.enter(timeout):
            return "TIMEOUT", self.session.screen.text()
        while time.time() < deadline:
            screen = self.screen()
            message = next((word for word in screen.split() if word.startswith("SYS-")), None)
            if message in answers:
                self.session._type(self.session.screen.input_fields()[0], answers.pop(message))
                if not self.enter(max(1, deadline - time.time())):
                    return "TIMEOUT", self.session.screen.text()
                continue
            if message is not None:
                return message, screen
            if READY in screen and "procedure is running" not in screen:
                return None, screen
        return "TIMEOUT", self.session.screen.text()

    def seu(self, member, kind, library, lines):
        """Enter a new member with SEU, end with option 1 and the defaults of
        the END OF JOB panel."""
        self.type_at_cursor("SEU %s,%s,,,%s" % (member, kind, library))
        self.session.press("Enter")
        self.wait_for("Enter or update statement number", 300)
        for number, line in enumerate(lines, start=2):
            self.type_at_cursor(line)
            self.session.press("Enter")
            self.wait_for("%04d.00" % number, 60)
        self.press("F7")
        self.wait_for("END OF JOB OPTION MENU", 60)
        self.session.type_into("Specify the option you want", "1")
        self.session.press("Enter")
        self.wait_for("Library member subtype", 60)
        self.session.press("Enter")
        self.wait_for(READY, 120)

    def stop_system(self, timeout=300):
        """STOP SYSTEM the way autoinstall powers a volume down
        (src/Install/Releases.cpp, powerDown): Sys Req, console mode, STOP
        SYSTEM typed at the cursor (its command line), Enter, SYS-5676, then
        SYS-5677 "STOP SYSTEM command has completed" once the console is read
        (an Enter)."""
        self.session.attention(system_request=True)
        self.wait_for("CONSOLE", timeout)
        self.type_at_cursor("STOP SYSTEM")
        self.session.press("Enter")
        self.wait_for("5676", timeout)
        if "5677" not in self.screen():
            self.press("Enter")
        return self.wait_for("5677", timeout)

    def stop_system_unprompted(self, timeout=180):
        """STOP SYSTEM the way an operator watching the screen does: wait for
        console mode, type the command on its command line, then only watch.
        Console mode and the SYS-5677 message must both come up with no
        further key; stop_system() presses Enter for them, which hides a
        system that needs it.  The command line is SSP 7.5's (row 23).
        MAIN's own text holds "System" and, not displayed, "Sub Console":
        only the exact capitals of the title say that console mode is up.
        A command typed on MAIN before that can be lost."""
        self.session.attention(system_request=True)
        self.wait_for("CONSOLE", 30)
        self.session.type_at(23, 6, "STOP SYSTEM")
        self.session.press("Enter")
        self.session.wait_for_text("STOP SYSTEM command has completed", timeout=timeout)

    def leave_console_mode(self, timeout=60):
        """Sys Req and Enter take the console back to the MAIN menu."""
        self.session.attention(system_request=True)
        self.press("Enter")
        return self.wait_for("Main System/36 help menu", timeout)


def make_library(operator, procedure=True, source=True, disk_file=True):
    """BLDLIBR SIM36LIB and the members and file asked for.  Raises
    AssertionError with the screen when SSP answers with a message."""
    def run(line):
        message, screen = operator.run(line)
        if message is not None:
            raise AssertionError("%s ended with %s\n%s" % (line, message, screen))

    run("BLDLIBR %s,20" % LIBRARY)
    if source:
        operator.seu(SOURCE, "S", LIBRARY, SOURCE_LINES)
    if procedure:
        operator.seu(PROCEDURE, "P", LIBRARY, PROCEDURE_LINES)
    if disk_file:
        run("FROMLIBR %s,SOURCE,%s,F1,,,%s" % (SOURCE, FILE, LIBRARY))
