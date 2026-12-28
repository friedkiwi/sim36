#!/usr/bin/env python3
"""A 27x132 display and a printer on TWX1 buses of the Advanced/36 CSP.

SSP's own configuration says 0.1 is a 3180 Model 2 display and 1.0 a printer
(the autoinstall r5 volume).  A listing on the display switches it to 27x132
and back; the Print key at MAIN reads the screen and prints it on the printer,
which takes a block of data at a time.  The machine definition declares
nothing on bus 1: the printer is there because it answers.
"""

import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from s36signon import MAIN_MENU, Emulator, port_base  # noqa: E402
from twx1drive import Printer, Terminal  # noqa: E402

# Of the current library, #LIBRARY: the stand-in types no shifted characters.
LISTING = "LISTLIBR DIR,PROC"


def wide(rows):
    return any(len(row) == 132 for row in rows)


def main():
    port = port_base() + 20
    terminal = None
    with Emulator() as emu:
        try:
            emu.listen()
            emu.command("set terminal twx1 0 listen 127.0.0.1:%d" % port)
            mark = emu.mark()
            emu.command("set terminal twx1 1 listen 127.0.0.1:%d" % (port + 1))
            emu.wait_monitor("twx1 1: listening", after=mark)
            printer = Printer(port + 1, 0)
            terminal = Terminal(port, 0, 1)
            emu.ipl()
            terminal.sign_on(emu, "YVANJ")
            terminal("station 1")
            terminal.sign_on(emu, "YVANJ2")
            print("the console and 0.1 signed on")

            def command(text):
                emu.idle(60)
                terminal("type " + text)
                terminal("wait 10 " + text)
                terminal("send Enter")
                terminal("sleep 0.5")

            command("SYSLIST CRT")
            emu.idle(60)
            command(LISTING)
            terminal("wait 60 LIBRARY - #LIBRARY")
            emu.idle(60)
            terminal("settle 10 6")
            if not wide(terminal.rows()):
                raise AssertionError("the listing is not on 27x132")
            for _ in range(200):
                if any("END OF SYSLIST DATA" in row for row in terminal.rows()):
                    break
                terminal("send Enter")
                terminal("sleep 0.2")
                emu.idle(60)
                terminal("sleep 0.2")
            terminal("send Enter")
            terminal("wait 60 " + MAIN_MENU)
            if wide(terminal.rows()):
                raise AssertionError("MAIN is still on 27x132")
            print("the listing was on 27x132, and MAIN is back on 24x80")

            emu.idle(60)
            terminal("send Print")
            deadline = time.monotonic() + 60
            while MAIN_MENU not in printer.text() and time.monotonic() < deadline:
                time.sleep(0.1)
            if MAIN_MENU not in printer.text():
                raise AssertionError("nothing was printed\n" + "\n".join(terminal.rows()))
            if printer.overrun:
                raise AssertionError("the printer was sent data it had no room for")
            print("PASS: the Print key's screen is on the twinax printer")
        except Exception:
            emu.command("show stations")
            time.sleep(1)
            print(emu.text()[-9000:], file=sys.stderr)
            raise
        finally:
            if terminal is not None:
                terminal.close()


if __name__ == "__main__":
    main()
