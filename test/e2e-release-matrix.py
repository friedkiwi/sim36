#!/usr/bin/env python3
"""One release, end to end and short: IPL, sign on, one command, STOP SYSTEM.

CMake registers it once per release (e2e_release_matrix_<release>), each on
that release's autoinstall volume only; the nightly workflow builds the
r3, r4 and r5.1 volumes for it (pull requests build r5 alone).

  - the machine IPLs as the model the volume was installed on (`show
    machine` says the disk chose it) and the console reaches the command
    display through the IPL sign-on;
  - STATUS USERS answers on the console (SYS-5590 or the status display);
  - STOP SYSTEM in console mode (Sys Req, as the installation's shutdown
    does it) stops SSP: console mode shows SYS-5677, "STOP SYSTEM command
    has completed".
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import e2e_machine as e2e  # noqa: E402

MODELS = {"r3": "5360", "r4": "5362", "r5": "5360", "r5.1": "5364"}


def main():
    volume, release = e2e.gate_volume()
    print("volume: %s" % release)
    check = e2e.Checks()
    m = e2e.Machine(volume, release)
    try:
        m.ipl()
        mark = m.mark()
        m.command("show machine")
        line = m.wait_monitor("machine model", timeout=30, after=mark)
        want = MODELS.get(release)
        check("IPLs as the model it was installed on (%s)" % want, want is None or ("model %s" % want) in line,
              line.strip())
        s = m.sign_on()
        check("the console signs on to the command display", True)
        e2e.enter_command(s, "STATUS USERS")
        deadline = time.monotonic() + 120
        answered = False
        while time.monotonic() < deadline and not answered:
            with s.lock:
                answered = s.screen.contains("SYS-5590") or s.screen.contains("STATUS")
            time.sleep(0.2)
        check("STATUS USERS answers", answered, s.screen.text() if not answered else "")
        # The status display (R3's ends with Cmd7) or the message: leave it.
        s.wait_for_invite(60)
        if s.screen.contains("Cmd7-End"):
            s.press("F7")
        elif not s.screen.contains(e2e.READY):
            s.press("Enter")
        e2e.wait_ready(s, 120)
        # As the installation's shutdown does it (src/Install/Releases.cpp,
        # powerDown): Sys Req for console mode, STOP SYSTEM, Enter; SSP
        # queues SYS-5677 for the console when the system has stopped, and
        # console mode shows it at the next Enter (whether it also lights
        # the message-waiting light depends on when console mode came up;
        # stop_system_message_waiting checks the light).
        s.attention(system_request=True)
        time.sleep(1)
        e2e.enter_command(s, "STOP SYSTEM")
        m.idle(60)
        deadline = time.monotonic() + 180
        shown = False
        while time.monotonic() < deadline and not shown:
            if s.invited.wait(5):
                s.press("Enter")
            for _ in range(20):
                with s.lock:
                    shown = s.screen.contains("5677")
                if shown:
                    break
                time.sleep(0.5)
        check("console mode shows SYS-5677 (STOP SYSTEM has completed)", shown,
              s.screen.text() if not shown else "")
    except Exception as e:  # noqa: BLE001 - reported, the gate fails
        check("no step failed", False, str(e))
        if m.session is not None:
            print(m.session.screen.render("=== W1 ==="))
        print(m.monitor_tail(30, lambda line: not line.startswith(("console: ", "printer "))))
    finally:
        m.quit()
    return check.summary()


if __name__ == "__main__":
    sys.exit(main())
