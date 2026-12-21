#!/usr/bin/env python3
"""Boot the shipped printer topology through SSP's file-rebuild completion.

The machine is test/default-printer-machine.sim.in: the console at 0.0, a
printer at 0.1, displays at 0.2..0.6.  W3 (0.2) binds while the unattended
IPL, and SSP's file rebuild, are still running; it must reach SIGN ON without a
processor check, and the A/36 host's printer-unit chain must then name the printer's
unit block.  The volume's SSP configuration must have the printer at 0.1:
the licensed SSP 7.5 volume, or the r5p fixture.  A volume fresh from
autoinstall stops even an unattended IPL at the console's IPL SIGN ON; the
monitor answers it (test/s36signon.py).
"""

import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import sim36env  # noqa: E402
from s36signon import Emulator  # noqa: E402
from tn5250drive import Session  # noqa: E402


def main():
    config = sim36env.default_config("default-printer-machine.sim.in",
                                     attach_mode=os.environ.get("S36_ATTACH_MODE", "overlay"))
    sim = Emulator(config)
    transcript = sim.transcript
    command = sim.command
    wait_monitor = sim.wait_monitor

    w3 = None
    try:
        command("set machine ipl-type unattend")
        port_base = int(os.environ.get("S36_PORT_BASE", "2300"))
        if port_base != 2300:
            command("set terminal multiplex listen 127.0.0.1:%d" % port_base)
            for station in range(2, 7):
                command("set station 0.%d listen 127.0.0.1:%d" %
                        (station, port_base + station))
        if os.environ.get("S36_PRINTER_IPL_TRACE"):
            command("trace " + os.environ["S36_PRINTER_IPL_TRACE"])
        if os.environ.get("S36_PRINTER_IPL_MEMBER"):
            command("trace member " + os.environ["S36_PRINTER_IPL_MEMBER"])
        mark = len(transcript)
        watches = [a.strip() for a in os.environ.get("S36_PRINTER_IPL_WATCH", "").split(",") if a.strip()]
        if watches:
            command("ipl pause")
            wait_monitor("IPL paused before instruction 1", timeout=30, after=mark)
            for address in watches:
                command("watch " + address)
            command("start")
        else:
            command("ipl")
        # Match the reported ordering: W3 binds while unattended IPL and its
        # rebuild are running.  A fast successful run can replace the progress
        # panel before the client polls it, so the non-racy oracle is the real
        # guest SIGN ON panel.  An instruction count or idle state never passes.
        w3 = Session(port_base, name="W3").connect(timeout=25)
        w3.wait_for_text("Connect to workstation", timeout=20)
        w3.type_into("Connect to workstation", "0.2")
        w3.press("Enter")
        idle = sim.mark()
        command("wait idle 180")
        wait_monitor("wait: guest is idle after", timeout=200, after=idle)
        sim.console_ipl_sign_on("OPER", after=mark)
        w3.wait_for_text("SIGN ON", timeout=int(os.environ.get("S36_PRINTER_IPL_TIMEOUT", "180")))
        if "CHECK [" in "".join(transcript[mark:]):
            raise AssertionError("SSP stopped on a processor check during printer rebuild")
        # QH51 is the A/36 host's printer-unit chain.  Its three-byte head at 0BCD must
        # name the D7E4 (PU) block #SVTUB built from command-82 discovery; this
        # keeps the regression on guest and A/36 host semantics rather than the older
        # synthetic printer monitor seam.
        printer_mark = len(transcript)
        command("dump 0BCD 3")
        wait_monitor("000bcd", timeout=10, after=printer_mark)
        printer_report = "".join(transcript[printer_mark:])
        qh51 = re.search(r"000bcd\s+([0-9a-f]{2})\s+([0-9a-f]{2})\s+([0-9a-f]{2})", printer_report, re.I)
        if qh51 is None or qh51.groups() == ("00", "00", "00"):
            raise AssertionError("SSP reached SIGN ON without a printer on QH51\n" + printer_report)
        # ... and the block it names is the printer's: "PU" (D7E4), unit 01.
        block = int("".join(qh51.groups()), 16)
        printer_mark = len(transcript)
        command("dump %06X 16" % block)
        wait_monitor("%06x" % block, timeout=10, after=printer_mark)
        row = re.search(r"%06x\s+((?:[0-9a-f]{2}\s+){13})" % block, "".join(transcript[printer_mark:]), re.I)
        if row is None:
            raise AssertionError("could not read the QH51 block at %06X" % block)
        head = row.group(1).split()
        if head[0:2] != ["d7", "e4"] or head[12] != "01":
            raise AssertionError("QH51 names %06X, which is not printer 0.1's PU block: %s" % (block, " ".join(head)))
        if os.environ.get("S36_PRINTER_IPL_TRACE_FULL"):
            print("".join(transcript))
        print("PASS: shipped PB-printer topology completed its IPL and W3 reached SIGN ON; "
              "QH51 names printer 0.1's PU block %06X" % block)
        return 0
    except Exception:
        print("=== printer IPL monitor tail ===", file=sys.stderr)
        lines = transcript if os.environ.get("S36_PRINTER_IPL_TRACE_FULL") else transcript[-240:]
        print("".join(lines), file=sys.stderr)
        if w3 is not None:
            print(w3.screen.render("=== W3 ===", fields=True), file=sys.stderr)
        raise
    finally:
        if w3 is not None:
            w3.close()
        sim.quit()
        try:
            os.unlink(config)
        except OSError:
            pass


if __name__ == "__main__":
    sys.exit(main())
