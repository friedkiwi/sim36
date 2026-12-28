#!/usr/bin/env python3
"""Sign on from twinax terminals on a TWX1 bus of the Advanced/36 CSP.

The stand-in terminal (tests/Twx1Terminal.cpp) is a display station that only
knows twinax commands, so what it shows was written by SIM/36's own work
station controller.  Nothing is plugged in while the machine IPLs: SSP waits
at its first display, as it does with the system console switched off.
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from s36signon import MAIN_MENU, Emulator, port_base  # noqa: E402
from twx1drive import Terminal  # noqa: E402


def main():
    port = port_base() + 20
    terminal = None
    with Emulator() as emu:
        try:
            emu.listen()
            emu.command("set terminal twx1 0 listen 127.0.0.1:%d" % port)
            emu.ipl()

            terminal = Terminal(port, 0, 2)
            terminal.sign_on(emu, "YVANJ")
            print("the console, plugged in after the IPL, signed on")

            terminal("station 2")
            terminal.sign_on(emu, "YVANJ2")
            print("a second station on the same cable signed on")

            # Help saves the screen and the command key brings it back.
            terminal("station 0")
            terminal("send Help")
            terminal("wait 30 HELP")
            emu.idle(30)
            terminal("send PF3")
            terminal("wait 30 " + MAIN_MENU)
            print("Help and back")

            # The console shows what it showed; the other station was
            # switched off, and SSP gives it a new sign-on display.
            terminal("unplug")
            emu.idle(30)
            terminal("sleep 1")
            terminal("plug")
            terminal("wait 30 " + MAIN_MENU)
            terminal("station 2")
            terminal("wait 60 SIGN ON")
            print("PASS: unplugged and plugged in again")
        except Exception:
            print(emu.text()[-6000:], file=sys.stderr)
            raise
        finally:
            if terminal is not None:
                terminal.close()


if __name__ == "__main__":
    main()
