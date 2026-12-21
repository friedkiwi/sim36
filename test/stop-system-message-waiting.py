#!/usr/bin/env python3
"""STOP SYSTEM from a menu session lights the console's message-waiting light.

The system operator types STOP SYSTEM on the command line of the console's
MAIN menu, not in console mode.  SSP (#CMCI) then queues SYS-5677 for the
console's message log instead of showing it, stages a Set Message Waiting
command in the console's unit block (+7C = 80) and posts SVC 0B action 2D.
The work-station entry's exit and display check issue the command, so the
console's indicator comes on.  (Sys Req then reaches console mode only when the
command router was not the last task to run; see As36WorkStation.cpp's
deliverWorkStationControllerFunction, so this gate does not press it.)

Asserted on the TN5250 client of station 0.0 and on the monitor:
  - the client receives RFC 1205 opcode 0B, Turn On Message Light;
  - `console show` says the indicator is on;
  - the trace shows the display check issuing command 33 for the console's unit.

SIM36_VOLUME  an SSP volume that signs on user YVANJ at the console (skipped
              when unset); CMake runs it on an autoinstall r5 volume when
              there is one (test/gate-volume.sh)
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
from tn5250drive import Session  # noqa: E402


def main():
    if not os.environ.get("SIM36_VOLUME"):
        print("SKIP: no volume (set SIM36_VOLUME to a System/36 volume image)")
        return 77
    config = sim36env.default_config("default-machine.sim.in", attach_mode="overlay")
    proc = subprocess.Popen(sim36env.command(config), cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, universal_newlines=True, bufsize=1)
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
                    raise TimeoutError("monitor did not report %r\n%s" % (text, "".join(transcript[-60:])))
                changed.wait(min(left, 0.25))

    session = None
    passed = failed = 0

    def check(name, ok):
        nonlocal passed, failed
        print("  %-60s %s" % (name, "PASS" if ok else "FAIL"))
        if ok:
            passed += 1
        else:
            failed += 1

    try:
        port_base = int(os.environ.get("S36_PORT_BASE", "2300"))
        command("set machine ipl-type unattend")
        if port_base != 2300:
            command("set terminal multiplex listen 127.0.0.1:%d" % port_base)
        mark = len(transcript)
        command("ipl")
        command("wait idle 90")
        wait_monitor("wait: guest is idle after", after=mark)

        session = Session(port_base, name="W1").connect(timeout=25)
        session.wait_for_text("Connect to workstation", timeout=20)
        session.type_into("Connect to workstation", "0.0")
        session.press("Enter")
        session.wait_for_text("SIGN ON", timeout=60)
        session.type_into("User ID", "YVANJ")
        session.fill_ipl_date_time()
        mark = len(transcript)
        command("wait idle 30")
        wait_monitor("wait: guest is idle after", timeout=35, after=mark)
        session.press("Enter")
        session.wait_for_main(timeout=90)
        check("console signed on to MAIN", True)
        # The indicator may already be on: SSP lights it for the messages the
        # IPL queued for the console.  Only what the stop sends counts here.
        command("trace csp")
        seen = len(session.records)
        session.type_at(22, 3, "STOP SYSTEM")
        session.press("Enter")

        def lit():
            with session.lock:
                return any(len(r) == 10 and r[9] == 0x0B for r in session.records[seen:])

        deadline = time.monotonic() + 120
        while not lit() and time.monotonic() < deadline:
            time.sleep(0.1)
        check("client receives Turn On Message Light (0B)", lit() and session.message_waiting)
        wait_monitor("issues command 33 (set message waiting on)", timeout=30)
        check("trace: the display check issues command 33", True)
        mark = len(transcript)
        command("console show")
        wait_monitor("console: message waiting indicator is ON", timeout=30, after=mark)
        check("`console show` reports the indicator on", True)
    except Exception as e:  # noqa: BLE001 - report and fail
        print("FAIL: %s" % e)
        if session is not None:
            print(session.screen.render("=== W1 ==="))
        with changed:
            lines = transcript[:]
        log = os.environ.get("S36_STOP_LOG")
        if log:
            with open(log, "w") as f:
                f.write("".join(lines))
        print("".join(line for line in lines[-400:] if not line.startswith("csp "))[-4000:])
        failed += 1
    finally:
        if session is not None:
            session.close()
        try:
            command("quit")
        except OSError:
            pass
        try:
            proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            proc.kill()
    print("%d passed, %d failed" % (passed, failed))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
