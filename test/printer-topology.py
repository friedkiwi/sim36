#!/usr/bin/env python3
"""The shipped printer topology, with SSP configured for it.

The machine is test/default-printer-machine.sim.in (console 0.0, printer 0.1,
displays 0.2..0.6) plus a display at 1.0, on a volume whose SSP configuration
has the system printer at 0.1, displays at 0.2..0.6 and nothing at 1.0: the
r5p fixture, or the licensed SSP 7.5 volume.

  - the IPL completes (the console's IPL sign-on answered where a fresh
    volume asks for it) and W3 (0.2) signs on to MAIN;
  - SSP's printer chain names the printer at 0.1, and its spool writer runs
    exactly one printer and has started it;
  - a client on 1.0, which SSP has no display station for, is told so, and
    the monitor says why; W3 never sees that notice;
  - nothing stops the processor.

Nothing from the volume is printed unless a check fails.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import s36signon  # noqa: E402
import sim36env  # noqa: E402

passed = failed = 0


def check(name, ok):
    global passed, failed
    print("  %-72s %s" % (name, "PASS" if ok else "FAIL"))
    if ok:
        passed += 1
    else:
        failed += 1


def main():
    config = sim36env.default_config("default-printer-machine.sim.in", attach_mode="overlay")
    emu = s36signon.Emulator(config)
    w3 = unconfigured = None
    try:
        emu.listen(stations=range(2, 7))
        emu.command("set station 1.0 role display")
        emu.command("set station 1.0 device-code 11")
        mark = emu.ipl()
        emu.console_ipl_sign_on("OPER", after=mark)
        w3 = s36signon.connect("0.2", name="W3")
        s36signon.sign_on(w3, "YVANJ", emu)
        check("W3 (0.2) signs on to MAIN", True)

        # The A/36 host's printer-unit chain (QH51, head at 0BCD) names the printer
        # unit block ("PU") #SVTUB built for the printer at unit 01.
        at = emu.mark()
        emu.command("dump 0BCD 3")
        emu.wait_monitor("000bcd", timeout=10, after=at)
        head = re.search(r"000bcd\s+([0-9a-f]{2})\s+([0-9a-f]{2})\s+([0-9a-f]{2})", emu.text(at), re.I)
        block = int("".join(head.groups()), 16) if head else 0
        unit = None
        if block:
            at = emu.mark()
            emu.command("dump %06X 16" % block)
            emu.wait_monitor("%06x" % block, timeout=10, after=at)
            row = re.search(r"%06x\s+((?:[0-9a-f]{2}\s+){13})" % block, emu.text(at), re.I)
            if row and row.group(1).split()[0:2] == ["d7", "e4"]:
                unit = row.group(1).split()[12]
        check("SSP's printer chain names a PU block for unit 01 (0.1)", unit == "01")

        # The spool writer runs exactly one printer, and has started it: the
        # one at 0.1 (CNFIGSSP's P1 on r5p; W2, the default name for address
        # 1, on SSP 7.5).  On the r5 fixture, whose SSP has its printer at
        # 1.0, there are two: P1 and the 0.1 printer the IPL found.
        emu.idle(30)
        w3.type_at(22, 3, "STATUS WRT")
        w3.press("Enter")
        w3.wait_for_text("SPOOL WRITER STATUS", timeout=60)
        s36signon.settle(w3)
        with w3.lock:
            writers = [w3.screen.row_text(r).split() for r in range(5, 12)]
        writers = [w for w in writers if w and re.match(r"^[A-Z#$@][A-Z0-9#$@]?$", w[0])]
        check("the spool writer runs one printer (%s), started" % " ".join(w[0] for w in writers),
              len(writers) == 1 and "Started" in writers[0])

        # A display SSP has no work station for.
        at = emu.mark()
        unconfigured = s36signon.Session(s36signon.port_base(), name="1.0", device_name="1.0").connect(timeout=25)
        try:
            unconfigured.wait_for_text("not configured in SSP", timeout=30)
            told = True
        except TimeoutError:
            told = False
        check("a client on 1.0 is told SSP has no display station there", told)
        try:
            emu.wait_monitor("station 1.0: client attached, but SSP has no display station configured at unit 10",
                             timeout=10, after=at)
            noted = True
        except TimeoutError:
            noted = False
        check("the monitor says why", noted)
        check("W3 is never shown the notice", not w3.screen.contains("not configured in SSP"))
        check("no processor check", "CHECK [" not in emu.text())
    except Exception as e:  # noqa: BLE001 - reported as a failure
        print("FAIL: %s" % e)
        check("the topology run completes", False)
        if w3 is not None:
            print(w3.screen.render("=== W3 ==="))
        print("".join(line for line in emu.transcript if not line.startswith("console:"))[-4000:])
    finally:
        for session in (w3, unconfigured):
            if session is not None:
                session.close()
        emu.quit()
        try:
            os.unlink(config)
        except OSError:
            pass
    print("%d passed, %d failed" % (passed, failed))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
