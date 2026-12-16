#!/usr/bin/env python3
"""Follow docs/installing-ssp-5.1.md from a blank disk to a signed-on CATALOG.

SIM36_SSP51_MEDIA names the directory the bitsavers archive S36-5.25.zip was
extracted into (the guide's work/ssp51): it must hold
S36-5.25/SSP-5.1/SSP51-*.IMD.  Without it the gate
is skipped.  Nothing from the media is stored in the repository: the
diskettes are converted, and the volume generated, in a temporary directory.

The guide's steps, in order: convert the diskettes with tools/imd2flat.py,
create a blank 200 MB disk, select machine model 5364, IPL attended from
SSP51-01, answer N to "Load functional microcode?", answer the diagnostics,
insert each volume SSP asks for until SSP stops the machine, then reset and
IPL from the generated disk.  W1 must reach the IPL sign-on screen; signing
on must reach MAIN, and CATALOG must print the VTOC.

S36_PORT_BASE moves the multiplexer (default 2300).
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import sim36env  # noqa: E402
from tn5250drive import Session  # noqa: E402

DISK_BYTES = 209715200
BASE_VOLUMES = ("01", "02", "05", "06", "07")
# What the guide says SSP asks for after volume 01, in order.
EXPECTED_REQUESTS = ["02", "05", "06", "07"]


def media():
    root = os.environ.get("SIM36_SSP51_MEDIA", "")
    if not root:
        print("SKIP: set SIM36_SSP51_MEDIA to the directory S36-5.25.zip was extracted into")
        sys.exit(77)
    tree = os.path.join(root, "S36-5.25")
    images = [os.path.join(tree, "SSP-5.1", "SSP51-%s.IMD" % v) for v in BASE_VOLUMES]
    missing = [p for p in images if not os.path.isfile(p)]
    if missing:
        print("SKIP: SIM36_SSP51_MEDIA has no %s" % ", ".join(missing))
        sys.exit(77)
    if not os.path.exists(sim36env.exe()):
        print("SKIP: no sim36 executable at %s (set SIM36)" % sim36env.exe())
        sys.exit(77)
    return images


def visible_rows(screen):
    """The screen as a 5250 display shows it: text after a non-display
    attribute (x'27', x'2F', x'37', x'3F') is blank until the next attribute."""
    rows, hidden = [], False
    for row in range(1, 25):
        out = []
        for col in range(1, 81):
            off = (row - 1) * 80 + (col - 1)
            b = screen.buf[off]
            if 0x20 <= b <= 0x3F or off in screen.attr_pos:
                hidden = (b & 0x07) == 0x07 and 0x20 <= b <= 0x3F
                out.append(" ")
            elif hidden:
                out.append(" ")
            else:
                out.append(screen.row_text(row)[col - 1])
        rows.append("".join(out).rstrip())
    return rows


def main():
    images = media()
    work = tempfile.mkdtemp(prefix="sim36-ssp51-")
    flat = os.path.join(work, "flat")
    disk = os.path.join(work, "ssp51-new.img")
    emu = None
    w1 = None
    failures = []

    def check(name, ok, detail=""):
        print("  %s %s%s" % ("PASS" if ok else "FAIL", name, ("  (%s)" % detail) if detail and not ok else ""))
        if not ok:
            failures.append(name)
        return ok

    try:
        # 2. Convert the diskettes.
        subprocess.run([sys.executable, os.path.join(ROOT, "tools", "imd2flat.py"), "-o", flat] + images,
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        # 3. Create a blank fixed disk.  The guide uses the monitor's
        # "create disk0 <file> 200M"; until that command is on main the gate
        # writes the same 209715200-byte image and attaches it (step 4).
        with open(disk, "wb") as f:
            f.truncate(DISK_BYTES)

        def image(name):
            return sim36env.monitor_path(os.path.join(flat, name + ".img"))

        port = int(os.environ.get("S36_PORT_BASE", "2300"))
        config = os.path.join(work, "ssp51.sim")
        with open(config, "w") as f:
            f.write("set terminal multiplex listen 127.0.0.1:%d\n" % port)
        emu = subprocess.Popen([sim36env.exe(), "-c", config], cwd=ROOT, stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1,
                               errors="replace")
        transcript = []
        changed = threading.Condition()

        def collect():
            for line in iter(emu.stdout.readline, ""):
                with changed:
                    transcript.append(line)
                    changed.notify_all()

        threading.Thread(target=collect, daemon=True).start()

        def command(line):
            emu.stdin.write(line + "\n")
            emu.stdin.flush()

        def monitor_text(after=0):
            with changed:
                return "".join(transcript[after:])

        def stopped(after):
            text = monitor_text(after)
            return "SRC posted: CHECK" in text or "machine check" in text

        # 4. Restore the base SSP volumes.
        command("set machine model 5364")
        command("set machine ipl-source diskette")
        command("set machine ipl-type attend")
        command("attach disk0 %s" % sim36env.monitor_path(disk))
        command("attach diskette0 %s ro" % image("SSP51-01"))
        time.sleep(1)
        if emu.poll() is not None:
            raise RuntimeError("sim36 exited at start-up:\n" + monitor_text())
        w1 = Session(port, name="W1", device_name="0.0")
        w1.connect(timeout=30)
        mark = len(transcript)
        command("ipl")

        def wait_screen(predicate, what, timeout):
            deadline = time.time() + timeout
            while time.time() < deadline:
                if emu.poll() is not None:
                    raise RuntimeError("sim36 exited (rc %s) waiting for %s:\n%s"
                                       % (emu.returncode, what, monitor_text()[-2000:]))
                if stopped(mark):
                    raise RuntimeError("the machine stopped waiting for %s:\n%s" % (what, monitor_text(mark)[-3000:]))
                rows = visible_rows(w1.screen)
                if predicate("\n".join(rows)):
                    w1.settle(quiet=1.0, timeout=30)
                    rows = visible_rows(w1.screen)
                    if predicate("\n".join(rows)):
                        return "\n".join(rows)
                time.sleep(0.5)
            raise TimeoutError("W1 did not show %s:\n%s" % (what, "\n".join(visible_rows(w1.screen))))

        screen = wait_screen(lambda s: "SSP GENERATION AND RELOAD - SIGN ON" in s, "the generation sign-on", 120)
        check("generation sign-on shows SYS-3908", "SYS-3908" in screen, screen)
        w1.type_into("functional microcode", "N")
        w1.press("Enter", wait_invite=60)
        screen = wait_screen(lambda s: "SSP GENERATION AND RELOAD - MESSAGES" in s, "the messages panel", 120)
        check("messages panel shows SYS-3908", "SYS-3908 System error--an invalid SSP was found" in screen, screen)
        w1.press("Enter", wait_invite=60)
        screen = wait_screen(lambda s: "SYS-3922" in s, "SYS-3922", 120)
        check("SYS-3922 SSP level error", "SYS-3922 SSP level error. SSP = 05, Microcode = 00" in screen, screen)
        w1.press("Enter", wait_invite=60)

        def request(s):
            volume = re.search(r"Insert diskette:\s+(\d\d)\s+of\s+11", s)
            return volume.group(1) if volume else None

        def machine_stopped():
            at = len(transcript)
            command("show status")
            for _ in range(20):
                text = monitor_text(at)
                if "machine " in text:
                    return "machine stopped" in text
                time.sleep(0.25)
            return False

        # The INPUT/OUTPUT panel keeps showing the last request while the
        # volume is read, so the next request is the first one that differs.
        requests = []
        while len(requests) < len(EXPECTED_REQUESTS):
            last = requests[-1] if requests else None
            screen = wait_screen(lambda s, last=last: "MESSAGES" in s or
                                 ("INPUT/OUTPUT" in s and request(s) not in (None, last)),
                                 "a media request", 900)
            if "MESSAGES" in screen:
                break
            wanted = request(screen)
            requests.append(wanted)
            if wanted not in BASE_VOLUMES:
                break
            command("diskette insert %s" % image("SSP51-" + wanted))
            w1.press("Enter", wait_invite=60)
        check("SSP asks for volumes 02, 05, 06 and 07", requests == EXPECTED_REQUESTS, repr(requests))

        # 5. Finish generation: the completion messages appear and SSP
        # stops the machine for the IPL from disk, with no further input.
        screen = wait_screen(lambda s: "SSP reload complete, remove diskettes." in s,
                             "the completion messages", 900)
        check("no microcode errors", "SYS-3913" not in screen, screen)
        deadline = time.time() + 300
        while time.time() < deadline and not machine_stopped():
            time.sleep(2)
        check("SSP stops the machine at the end of generation", machine_stopped())

        # IPL the generated disk.
        command("diskette eject")
        command("reset --yes")
        command("set machine ipl-source disk")
        mark = len(transcript)
        command("ipl")
        screen = wait_screen(lambda s: "IPL SIGN ON" in s, "the IPL sign-on", 300)
        check("IPL from the generated disk reaches IPL SIGN ON", "IPL SIGN ON" in screen, screen)

        # Sign on with a date after SSP's own (031687) and before 2000, then
        # run CATALOG.  A date warning (SYS-5518 / SYS-5519) takes one Enter.
        w1.type_into("User ID", "OPER")
        w1.type_into("Date", "121687")
        w1.type_into("Time", "120000")
        w1.press("Enter", wait_invite=120)
        screen = wait_screen(lambda s: "Ready for option number or command" in s or "Press Enter to continue" in s,
                             "MAIN or a date warning", 300)
        if "Press Enter to continue" in screen:
            w1.press("Enter", wait_invite=120)
            screen = wait_screen(lambda s: "Ready for option number or command" in s, "MAIN", 300)
        check("sign-on reaches the MAIN menu", "Main System/36 help menu" in screen, screen)
        printed = len(transcript)
        w1.type_into("Cmd1-Resume job", "CATALOG")
        w1.press("Enter", wait_invite=120)
        deadline = time.time() + 300
        while time.time() < deadline and "END OF VTOC DISPLAY" not in monitor_text(printed):
            if stopped(mark):
                break
            time.sleep(0.5)
        out = monitor_text(printed)
        check("CATALOG prints the VTOC", "END OF VTOC DISPLAY" in out and "PACK - SYSSSP" in out, out[-2000:])
        check("the machine did not stop", not stopped(mark), monitor_text(mark)[-2000:])
    except Exception as e:  # noqa: BLE001 - a gate reports, it does not trace back
        print("  FAIL %s" % e)
        failures.append("exception")
    finally:
        if w1 is not None:
            w1.close()
        if emu is not None:
            try:
                command("stop")
                command("quit")
                emu.wait(timeout=20)
            except Exception:  # noqa: BLE001
                emu.kill()
        shutil.rmtree(work, ignore_errors=True)

    if failures:
        print("FAIL: %d check(s) failed" % len(failures))
        return 1
    print("PASS: SSP 5.1 generated from the install media, IPLed from disk, signed on and ran CATALOG")
    return 0


if __name__ == "__main__":
    sys.exit(main())
