#!/usr/bin/env python3
"""Prove listeners outlive lazy machine construction and reset, and that a
machine that has run IPLs again without a reset, after POWER OFF too.

On a volume fresh from autoinstall the system console's IPL sign-on must be
answered before the other displays leave "IPL is in progress"; the monitor
answers it (test/s36signon.py), as an operator at the console would.
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from s36signon import Emulator, connect, port_base, settle, sign_on  # noqa: E402
from tn5250drive import Session  # noqa: E402


emu = Emulator()
w2 = console = None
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

    # `ipl` on the machine as it stands: signed on, then signed on again.
    for name in ("second", "third"):
        sign_on(w2, "YVANJ", emu)
        emu.idle(60)
        emu.command("stop")
        generation = w2.generation
        mark = emu.ipl(idle=120)
        signed_on = emu.console_ipl_sign_on("OPER", after=mark)
        w2.wait_for_change(timeout=60, since=generation)
        w2.wait_for_text("SIGN ON", timeout=60)
        if w2.sock is None or w2._stop:
            raise AssertionError("W2 socket did not survive the %s IPL" % name)
        print("same W2 socket reached SIGN ON after the %s IPL of one machine" % name)

    # The console powers the system off, and `ipl` powers it on.
    console = connect("0.0")
    if not signed_on:
        sign_on(console, "YVANJ", emu)
    console.wait_for_main(timeout=60)
    emu.idle(60)
    settle(console)
    mark = emu.mark()
    console.type_at(22, 3, "POWER OFF")
    console.press("Enter")
    deadline = time.time() + 90
    while "wait: no execution in progress" not in emu.text(mark):
        if time.time() > deadline:
            raise TimeoutError("POWER OFF did not stop the machine\n" + emu.text(mark)[-3000:])
        emu.command("wait idle 1")
        time.sleep(0.5)
    if "system powered off by SSP" not in emu.text(mark):
        raise AssertionError("POWER OFF stopped the machine without switching it off\n" + emu.text(mark)[-3000:])
    # Without its client the console is the monitor's again, which answers
    # the IPL sign-on.
    console.close()
    generation = w2.generation
    mark = emu.ipl(idle=120)
    emu.console_ipl_sign_on("OPER", after=mark)
    w2.wait_for_change(timeout=60, since=generation)
    w2.wait_for_text("SIGN ON", timeout=60)
    print("same W2 socket reached SIGN ON after POWER OFF and an IPL")
finally:
    if console is not None:
        console.close()
    if w2 is not None:
        w2.close()
    emu.quit()
