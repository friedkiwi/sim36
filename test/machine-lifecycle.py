#!/usr/bin/env python3
"""Prove listeners outlive lazy machine construction and reset.

On a volume fresh from autoinstall the system console's IPL sign-on must be
answered before the other displays leave "IPL is in progress"; the monitor
answers it (test/s36signon.py), as an operator at the console would.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from s36signon import Emulator, port_base  # noqa: E402
from tn5250drive import Session  # noqa: E402


emu = Emulator()
w2 = None
try:
    emu.listen()
    # The default command file has completed, but no Machine exists. The
    # Station 0.1 can already be selected and parked before IPL.
    w2 = Session(port_base(), name="pre-IPL W2").connect(timeout=20)
    w2.wait_for_text("Connect to workstation", timeout=20)
    w2.type_into("Connect to workstation", "0.1")
    w2.press("Enter")
    w2.wait_for_text("Waiting for IPL", timeout=20)
    print("multiplexer accepted W2 before IPL")

    mark = emu.ipl(idle=120)
    emu.console_ipl_sign_on("OPER", after=mark)
    w2.wait_for_text("SIGN ON", timeout=60)
    print("preconnected W2 reached SIGN ON after lazy construction")

    # Construction settings are latched until reset.
    mark = emu.mark()
    emu.command("set machine task-work-area 61")
    emu.wait_monitor("definition is latched by the current IPL", 10, after=mark)

    generation = w2.generation
    mark = emu.mark()
    emu.command("reset --yes")
    emu.wait_monitor("reset complete; machine stopped and configuration editable", 20, after=mark)
    emu.command("set machine task-work-area 61")
    mark = emu.ipl(idle=120)
    emu.console_ipl_sign_on("OPER", after=mark)
    w2.wait_for_change(timeout=60, since=generation)
    w2.wait_for_text("SIGN ON", timeout=60)
    if w2.sock is None or w2._stop:
        raise AssertionError("W2 socket did not survive reset and reconstruction")
    print("same W2 socket survived reset and reached SIGN ON after reconstruction")
finally:
    if w2 is not None:
        w2.close()
    emu.quit()
