#!/usr/bin/env python3
"""A 27x132 listing on a 3180 Model 2 display station, end to end.

SSP decides a station's screen size from the device code its own
configuration (CNFIGSSP) gives the station; the r5 volume's setup
(test/autoinstall-volume-setup.py) configures 0.1..0.6 as 3180 Model 2
displays, device code 11, which are 27x132.  `SYSLIST CRT` then lists on the
display, and SSP switches the station to 27x132 with Clear Unit Alternate
for the listing and back to 24x80 with Clear Unit afterwards.

W2 (0.1) negotiates IBM-3477-FC, a 27x132 terminal type (RFC 1205
section 2), and has to show the listing on 27 rows of 132 columns: the
column headings run past column 80 and SSP's prompt sits below row 24.  At
the end of the listing W2 returns to MAIN on a 24x80 screen.

W3 (0.2) negotiates IBM-3179-2, a 24x80 terminal type, and runs the same
listing.  The emulator passes SSP's stream through unchanged and tells the
operator, once, that the station was switched to 27x132 while its client
said it is 24x80; `stations` counts the requests.  W2 is never reported.
"""

import os
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import sim36env  # noqa: E402
from tn5250drive import WIDE_COLS, WIDE_ROWS, Session  # noqa: E402

LISTING = "LISTLIBR ALL,PROC,#LIBRARY"
WARNING = "SSP switched this station to 27x132 (Clear Unit Alternate)"


def main():
    config = sim36env.default_config()
    proc = subprocess.Popen(sim36env.command(config), cwd=ROOT,
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, universal_newlines=True,
                            bufsize=1)
    transcript = []
    changed = threading.Condition()

    def collect():
        for line in proc.stdout:
            with changed:
                transcript.append(line)
                changed.notify_all()

    threading.Thread(target=collect, daemon=True).start()

    def command(line):
        proc.stdin.write(line + "\n")
        proc.stdin.flush()

    def wait_monitor(text, timeout=90, after=0):
        deadline = time.time() + timeout
        with changed:
            while not any(text in line for line in transcript[after:]):
                left = deadline - time.time()
                if left <= 0:
                    raise TimeoutError("monitor did not report %r\n%s" %
                                       (text, "".join(transcript[-80:])))
                changed.wait(min(left, 0.25))

    def idle(timeout=30):
        mark = len(transcript)
        command("wait idle %d" % timeout)
        wait_monitor("wait: guest is idle after", timeout=timeout + 5, after=mark)

    def fail(session, why):
        print("=== %s SCREEN (%dx%d) ===" % (session.name, session.screen.rows, session.screen.cols),
              file=sys.stderr)
        print(session.screen.render(fields=True), file=sys.stderr)
        print("=== MONITOR TAIL ===", file=sys.stderr)
        with changed:
            print("".join(transcript[-120:]), file=sys.stderr)
        raise AssertionError("%s: %s" % (session.name, why))

    def check(session, condition, why):
        if not condition:
            fail(session, why)

    def wait_for(session, predicate, why, timeout=90):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            with session.lock:
                if predicate(session.screen):
                    return
            time.sleep(0.05)
        fail(session, "timed out waiting for " + why)

    def sign_on(port_base, station, user, terminal_type):
        session = Session(port_base, name="W%d" % (station + 1),
                          device_type=terminal_type).connect(timeout=25)
        session.wait_for_text("Connect to workstation", timeout=20)
        session.type_into("Connect to workstation", "0.%d" % station)
        session.press("Enter")
        session.wait_for_text("SIGN ON", timeout=60)
        session.type_into("User ID", user)
        session.fill_ipl_date_time()
        idle()
        session.press("Enter")
        session.wait_for_main(timeout=90)
        return session

    def enter(session, timeout=60):
        """Press Enter and wait until SSP has taken it: the keyboard stays
        locked from the Enter until the host's next read, and until then the
        screen is the one from before the Enter."""
        session.press("Enter")
        try:
            session.wait_for_invite(timeout)
        except TimeoutError:
            fail(session, "SSP did not take the Enter")
        idle(60)
        session.settle(quiet=0.3, timeout=5)

    def run(session, line):
        session.type_at(22, 3, line)
        enter(session)

    sessions = []
    try:
        command("set machine ipl-type unattend")
        port_base = int(os.environ.get("S36_PORT_BASE", "2300"))
        if port_base != 2300:
            command("set terminal multiplex listen 127.0.0.1:%d" % port_base)
            for station in range(1, 7):
                command("set station 0.%d listen 127.0.0.1:%d" % (station, port_base + station))
        mark = len(transcript)
        command("ipl")
        command("wait idle 90")
        wait_monitor("wait: guest is idle after", after=mark)

        # W1, the console, first: on an unattended IPL its sign-on completes
        # work station initialization.
        sessions.append(sign_on(port_base, 0, "YVANJ", "IBM-3179-2"))
        wide = sign_on(port_base, 1, "YVANJ2", "IBM-3477-FC")
        sessions.append(wide)
        narrow = sign_on(port_base, 2, "YVANJ3", "IBM-3179-2")
        sessions.append(narrow)
        print("W1..W3 signed on; W2 is an IBM-3477-FC, W3 an IBM-3179-2")

        # --- W2: the listing on a 27x132 screen.
        run(wide, "SYSLIST CRT")
        check(wide, (wide.screen.rows, wide.screen.cols) == (24, 80),
              "MAIN is not on a 24x80 screen before the listing")
        listing_mark = len(transcript)
        run(wide, LISTING)
        wait_for(wide, lambda s: s.contains("LIBRARY - #LIBRARY"), "the listing's heading")
        with wide.lock:
            screen = wide.screen
            check(wide, (screen.rows, screen.cols) == (WIDE_ROWS, WIDE_COLS),
                  "the listing is not on a 27x132 screen")
            check(wide, screen.alternate_refused == 0, "W2 refused Clear Unit Alternate")
            heading = screen.find("SECTORS")
            check(wide, heading is not None and heading[1] > 80,
                  "the listing's last column heading is not past column 80: %r" % (heading,))
            prompt = screen.find("SYS-")
            check(wide, prompt is not None and prompt[0] > 24,
                  "SSP's listing prompt is not below row 24: %r" % (prompt,))
        print("W2: the listing is on 27x132; its headings reach column %d, SSP's prompt is on row %d"
              % (heading[1] + len("SECTORS") - 1, prompt[0]))

        # Page through to the end of the listing, then back to MAIN.
        for _ in range(200):
            with wide.lock:
                if wide.screen.contains("END OF SYSLIST DATA"):
                    break
                check(wide, (wide.screen.rows, wide.screen.cols) == (WIDE_ROWS, WIDE_COLS),
                      "the listing left 27x132 before its end")
            enter(wide)
        else:
            fail(wide, "the listing did not end within 200 pages")
        wide.press("Enter")
        wait_for(wide, lambda s: s.contains("Main System/36 help menu"), "MAIN after the listing")
        check(wide, (wide.screen.rows, wide.screen.cols) == (24, 80),
              "MAIN after the listing is not on a 24x80 screen")
        print("W2: the listing ended and MAIN is back on 24x80")
        with changed:
            text = "".join(transcript[listing_mark:])
        check(wide, WARNING not in text, "the operator was told W2 cannot show 27x132")

        # --- W3: the same listing to a client that said it is 24x80.
        mark = len(transcript)
        run(narrow, "SYSLIST CRT")
        run(narrow, LISTING)
        wait_monitor(WARNING, timeout=60, after=mark)
        with changed:
            warnings = [line for line in transcript[mark:] if WARNING in line]
        check(narrow, len(warnings) == 1 and "station 0.2: " + WARNING in warnings[0],
              "expected one warning naming station 0.2, got %r" % warnings)
        check(narrow, narrow.screen.alternate_refused >= 1,
              "W3 never received Clear Unit Alternate")
        mark = len(transcript)
        command("stations")
        wait_monitor("27x132 (Clear Unit Alternate) sent", timeout=10, after=mark)
        time.sleep(0.5)
        with changed:
            inventory = "".join(transcript[mark:])
        check(narrow, "terminal IBM-3477-FC (27x132)" in inventory and "terminal IBM-3179-2 (24x80)" in inventory,
              "stations does not show each client's screen size\n" + inventory)
        print("W3: the operator was told once that station 0.2's client is 24x80")

        print("PASS: a 27x132 listing renders on a 27x132 terminal, and a 24x80 one is reported")
    finally:
        for session in sessions:
            session.close()
        if proc.poll() is None:
            command("quit")
            try:
                proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                proc.kill()
        try:
            os.unlink(config)
        except OSError:
            pass


if __name__ == "__main__":
    main()
