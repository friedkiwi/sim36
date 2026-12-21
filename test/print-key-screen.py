#!/usr/bin/env python3
"""The Print key prints the display's screen on the system printer.

Pressing Print at the MAIN menu sends AID F6 (cursor and AID only, as lib5250
does).  SSP then issues SVC 43 command 62, Read Screen: the controller asks
the terminal for its regen buffer (5250 ESC 62, RFC 1205 opcode 08) and
copies it to SSP's buffer (the 5250 display's read-screen action).  SSP prints the image on
the session's printer and tells the operator the print is scheduled.

Asserted:
  - the station signs on to MAIN and Print is answered (no processor CHECK);
  - the trace shows command 62 completing with the terminal's image;
  - the printer prints the MAIN menu: its title and its last option line,
    each as shown on the display, in screen order;
  - the display then shows SSP's message on its error line.

Nothing from the volume is printed, on success or failure: the checks report
only whether they passed.

SIM36_VOLUME / SIM36_AUTOINSTALL_VOLUMES  the volume (test/sim36env.py);
              CMake runs it on the autoinstall r5 volume (printer at 1.0)
S36_PRINT_KEY_PRINTER  the system printer's address (default 1.0)
S36_PRINT_KEY_USER     the user to sign on (default YVANJ)
"""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import s36signon  # noqa: E402
import sim36env  # noqa: E402
from s36signon import Emulator, connect, sign_on  # noqa: E402

TITLE = s36signon.MAIN_MENU
LAST_OPTION = "Sign off the system"


def printed_lines(text, printer):
    prefix = "printer %s: " % printer
    out = []
    for line in text.splitlines():
        if line.startswith(prefix):
            body = line[len(prefix):]
            if not (body.startswith("[") and body.endswith("]")):
                out.append(body.rstrip())
    return out


def main():
    volume = sim36env.volume()   # exits 77 without one
    del volume
    printer = os.environ.get("S36_PRINT_KEY_PRINTER", "1.0")
    user = os.environ.get("S36_PRINT_KEY_USER", "YVANJ")
    passed = failed = 0

    def check(name, ok):
        nonlocal passed, failed
        print("  %-62s %s" % (name, "PASS" if ok else "FAIL"))
        if ok:
            passed += 1
        else:
            failed += 1
        return ok

    emu = Emulator(sim36env.default_config("default-machine.sim.in", attach_mode="overlay"))
    session = None
    try:
        emu.command("set station %s role printer" % printer)
        emu.command("set station %s output console" % printer)
        emu.listen()
        mark = emu.ipl()
        emu.console_ipl_sign_on("OPER", after=mark)
        session = connect("0.1")
        sign_on(session, user, emu)
        check("display 0.1 signed on to MAIN", True)
        s36signon.settle(session)
        with session.lock:
            rows = [session.screen.row_text(r).rstrip() for r in range(1, 25)]
        title_row = next((r for r, t in enumerate(rows) if TITLE in t), None)
        last_row = next((r for r, t in enumerate(rows) if LAST_OPTION in t), None)
        if not check("MAIN shows its title and last option", title_row is not None and last_row is not None):
            return 1

        emu.idle(30)
        mark = emu.mark()
        emu.trace("ws")   # armed before the key, or a loaded host can outrun it
        generation = session.generation
        session.press("PRINT")
        emu.wait_monitor("Read Screen COMPLETE", timeout=60, after=mark)
        trace = emu.text(mark)
        m = re.search(r"Read Screen COMPLETE: IOB \w+, terminal image (\d+) byte", trace)
        check("command 62 completed with the terminal's 1920-byte image", m is not None and m.group(1) == "1920")
        check("no processor check", "SVC not serviced" not in trace and "SRC posted" not in trace)

        # SSP prints, then ends the job with Clear Printer (command 40).
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            lines = printed_lines(emu.text(mark), printer)
            if any(TITLE in l for l in lines) and any(LAST_OPTION in l for l in lines):
                break
            time.sleep(0.25)
        emu.command("trace none")
        lines = printed_lines(emu.text(mark), printer)
        title = [l for l in lines if TITLE in l]
        last = [l for l in lines if LAST_OPTION in l]
        check("printer %s printed the screen's title" % printer, len(title) == 1)
        check("printer %s printed the screen's last option" % printer, len(last) == 1)
        if title and last:
            # Same text as the display shows (the print starts in column 1
            # where the display's column 1 is the screen's first position).
            shown_title, shown_last = rows[title_row].strip(), rows[last_row].strip()
            check("printed lines carry the displayed text",
                  title[0].strip() == shown_title and last[0].strip().startswith(shown_last.split("  ")[0]))
            check("printed in screen order", lines.index(title[0]) < lines.index(last[0]))

        # The display reports the print on its error line.
        session.wait_for_change(timeout=30, since=generation)
        s36signon.settle(session)
        with session.lock:
            error_line = session.screen.row_text(24).strip()
        check("display shows a message on its error line", bool(error_line))
    except Exception as e:  # noqa: BLE001 - report and fail, without guest text
        print("FAIL: %s" % type(e).__name__)
        failed += 1
    finally:
        if session is not None:
            session.close()
        emu.quit()
    print("%d passed, %d failed" % (passed, failed))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
