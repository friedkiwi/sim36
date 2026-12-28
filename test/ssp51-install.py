#!/usr/bin/env python3
"""Follow docs/installing-ssp-5.1.md from a blank disk to an RPG II program.

SIM36_SSP51_MEDIA names the directory the bitsavers archive S36-5.25.zip was
extracted into (the guide's work/ssp51): it must hold
S36-5.25/SSP-5.1/SSP51-*.IMD and the licensed-program diskettes
S36-5.25/S36UTIL1.IMD, S36UTIL2.IMD and S36RPGII.IMD.  Without them the gate
is skipped.  Nothing from the media is stored in the repository: the
diskettes are converted, and the volume generated, in a temporary directory.

The guide's steps, in order: convert the diskettes with tools/imd2flat.py,
create a blank 200 MB disk, select machine model 5364, IPL attended from
SSP51-01, answer N to "Load functional microcode?", answer the diagnostics,
insert each volume SSP asks for until SSP stops the machine, then reset and
IPL from the generated disk.  W1 must reach the IPL sign-on screen; signing
on must reach MAIN, and CATALOG must print the VTOC.

Then the licensed programs (section 7): CNFIGSSP adds the utilities and RPG
II to the master configuration, SSP asks for each diskette by label and
volume, and must install each product without a SYS-2176 "drive not ready"
in between.  After the IPL it asks for, SEU enters a small RPG II program,
RPGC compiles it and the program prints HELLO on the printer.  Five more
SEU and RPGC jobs follow, then a 60-statement SEU session that is saved,
reopened and read back, and the machine must still be running.

Last, IDDU (section 9): a second CNFIGSSP pass adds IDDU and its online
information.  Its restore expands the compressed diskette files #USERDCT
(SSP51-09), #IDDUSMP and #IDDFLDR (SSP51-10) with SVC 45, diskette data
compression; IDDU must install, and run after the IPL that follows.

Every step is announced on stdout as it starts, so a stall shows where.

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
# The SSP volumes the IDDU install reads: 07 and 08 (STUP, which runs past
# the end of 07), 09 (IDDU), 04 (the online information support) and 10
# (IDDU's online information).
IDDU_VOLUMES = ("04", "08", "09", "10")
# What the guide says SSP asks for after volume 01, in order.
EXPECTED_REQUESTS = ["02", "05", "06", "07"]

# The licensed-program diskettes, by the label and volume SSP asks for.  Two
# captures have sectors ImageDisk could not read, none of them inside a file:
# SSP51-11's label record 3 (C0 H0 R3), which SSP rewrites at the start of
# every diskette job, and S36RPGII's C48/C49 H1 R7, past its last file (the
# data ends at C34).  The gate converts those two with --allow-bad and checks
# that these are the only sectors zero-filled.
PRODUCT_DISKETTES = {
    "5727-SS6, 11": ("SSP-5.1/SSP51-11.IMD", ["0/0/3"]),
    "5727-UT6, 1": ("S36UTIL1.IMD", []),
    "5727-UT6, 2": ("S36UTIL2.IMD", []),
    "5727-RG6, 1": ("S36RPGII.IMD", ["48/1/7", "49/1/7"]),
}
# What SSP asks for when CNFIGSSP adds the utilities and RPG II, in order:
# the online problem determination support first (the master configuration
# has it), then the utilities and RPG.
EXPECTED_PRODUCT_REQUESTS = ["5727-SS6, 11", "5727-UT6, 1", "5727-UT6, 2", "5727-RG6, 1"]
# What SSP asks for when the second pass adds IDDU, in order.  Volume 08
# follows 07 by an end of volume (SYS-1485), not by name.
EXPECTED_IDDU_REQUESTS = ["5727-SS6, 7", "5727-SS6, 9", "5727-SS6, 4", "5727-SS6, 10"]
IDDU_MESSAGES = ["IDDU has been installed", "IDDU online information has been installed"]
INSTALLED_MESSAGES = ["SEU has been installed", "Source formats for SEU have been installed",
                      "WSU has been installed", "SDA has been installed", "DFU has been installed",
                      "RPG has been installed"]
# SEU and RPGC jobs run after the first one.  Two used to be enough to
# exhaust the work station work space.
REPEATED_JOBS = 5
# The long SEU session: statements entered, saved, reopened and read back.
LONG_SEU_STATEMENTS = 60
LONG_SEU_TEXT = "*  LONG SESSION STATEMENT %04d"
# A minimal RPG II program, as (column, text) per statement: print HELLO.
RPG_SOURCE = [
    [(6, "H"), (75, "HELLO")],
    [(6, "F"), (7, "PRINT"), (15, "O"), (19, "F"), (21, "132"), (25, "132"), (40, "PRINTER")],
    [(6, "C"), (28, "SETON"), (54, "LR")],
    [(6, "O"), (7, "PRINT"), (15, "T"), (18, "1"), (24, "LR")],
    [(6, "O"), (43, "5"), (45, "'HELLO'")],
]


def statement(columns):
    line = [" "] * 80
    for col, text in columns:
        line[col - 1:col - 1 + len(text)] = list(text)
    return "".join(line).rstrip()


def media():
    root = os.environ.get("SIM36_SSP51_MEDIA", "")
    if not root:
        print("SKIP: set SIM36_SSP51_MEDIA to the directory S36-5.25.zip was extracted into")
        sys.exit(77)
    tree = os.path.join(root, "S36-5.25")
    images = [os.path.join(tree, "SSP-5.1", "SSP51-%s.IMD" % v) for v in BASE_VOLUMES]
    products = [os.path.join(tree, name) for name, _ in PRODUCT_DISKETTES.values()]
    products += [os.path.join(tree, "SSP-5.1", "SSP51-%s.IMD" % v) for v in IDDU_VOLUMES]
    missing = [p for p in images + products if not os.path.isfile(p)]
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
    started = time.time()

    def step(text):
        print("[%4ds] %s" % (time.time() - started, text), flush=True)

    def check(name, ok, detail=""):
        print("  %s %s%s" % ("PASS" if ok else "FAIL", name, ("  (%s)" % detail) if detail and not ok else ""),
              flush=True)
        if not ok:
            failures.append(name)
        return ok

    try:
        # 2. Convert the diskettes.
        step("converting the SSP diskettes")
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

        # The monitor reads its input on its own thread, so a key pressed on
        # W1 right after a bare "attach diskette0" can reach SSP first, and
        # SSP then reads the diskette still in the drive (SYS-3904).  Wait
        # for the monitor's report of the new medium before going on.
        def insert(path, timeout=60):
            at = len(transcript)
            command("attach diskette0 %s" % path)
            deadline = time.time() + timeout
            with changed:
                while "diskette drive: " not in "".join(transcript[at:]):
                    left = deadline - time.time()
                    if left <= 0:
                        raise TimeoutError("the monitor did not report the inserted diskette %s" % path)
                    changed.wait(left)

        def monitor_text(after=0):
            with changed:
                return "".join(transcript[after:])

        def stopped(after):
            text = monitor_text(after)
            return "SRC posted: CHECK" in text or "machine check" in text or "error stop" in text

        # 4. Restore the base SSP volumes.
        step("starting sim36 and IPLing SSP51-01")
        command("set machine model 5364")
        command("set machine ipl-source diskette")
        command("set machine ipl-type attend")
        command("attach disk0 %s" % sim36env.monitor_path(disk))
        command("set diskette0 readonly")
        command("attach diskette0 %s" % image("SSP51-01"))
        time.sleep(1)
        if emu.poll() is not None:
            raise RuntimeError("sim36 exited at start-up:\n" + monitor_text())
        w1 = Session(port, name="W1", device_name="0.0")
        w1.connect(timeout=30)
        mark = len(transcript)
        command("ipl")

        def wait_screen(predicate, what, timeout=120):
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

        step("waiting for the generation sign-on")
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
            step("SSP asks for volume %s" % wanted)
            if wanted not in BASE_VOLUMES:
                break
            insert(image("SSP51-" + wanted))
            w1.press("Enter", wait_invite=60)
        check("SSP asks for volumes 02, 05, 06 and 07", requests == EXPECTED_REQUESTS, repr(requests))

        # 5. Finish generation: the completion messages appear and SSP
        # stops the machine for the IPL from disk, with no further input.
        step("waiting for generation to finish")
        screen = wait_screen(lambda s: "SSP reload complete, remove diskettes." in s,
                             "the completion messages", 900)
        check("no microcode errors", "SYS-3913" not in screen, screen)
        deadline = time.time() + 300
        while time.time() < deadline and not machine_stopped():
            time.sleep(2)
        check("SSP stops the machine at the end of generation", machine_stopped())

        # IPL the generated disk.
        # SSP writes label record 3 of every diskette a job reads, so the
        # licensed-program diskettes go into a writable drive.
        def ipl_from_disk():
            command("eject diskette0")
            command("reset --yes")
            command("set machine ipl-source disk")
            command("set diskette0 writable")
            command("ipl")
            return wait_screen(lambda s: "IPL SIGN ON" in s, "the IPL sign-on", 300)

        # Sign on with a date after SSP's own (031687) and before 2000.  A
        # date warning (SYS-5518 / SYS-5519) takes one Enter.
        def sign_on(date):
            w1.type_into("User ID", "OPER")
            w1.type_into("Date", date)
            w1.type_into("Time", "120000")
            w1.press("Enter", wait_invite=120)
            screen = wait_screen(lambda s: "Ready for option number or command" in s or "Press Enter to continue" in s,
                                 "MAIN or a date warning", 300)
            if "Press Enter to continue" in screen:
                w1.press("Enter", wait_invite=120)
                screen = wait_screen(lambda s: "Ready for option number or command" in s, "MAIN", 300)
            return screen

        def printed_since(at, text, what, timeout=300):
            deadline = time.time() + timeout
            while time.time() < deadline and text not in monitor_text(at):
                if stopped(mark):
                    raise RuntimeError("the machine stopped waiting for %s:\n%s" % (what, monitor_text(mark)[-3000:]))
                time.sleep(0.5)
            return monitor_text(at)

        step("IPL from the generated disk")
        mark = len(transcript)
        screen = ipl_from_disk()
        check("IPL from the generated disk reaches IPL SIGN ON", "IPL SIGN ON" in screen, screen)
        step("signing on and running CATALOG")
        screen = sign_on("121687")
        check("sign-on reaches the MAIN menu", "Main System/36 help menu" in screen, screen)
        printed = len(transcript)
        w1.type_into("Cmd1-Resume job", "CATALOG")
        w1.press("Enter", wait_invite=120)
        out = printed_since(printed, "END OF VTOC DISPLAY", "the VTOC")
        check("CATALOG prints the VTOC", "END OF VTOC DISPLAY" in out and "PACK - SYSSSP" in out, out[-2000:])

        # 7. Install the licensed programs: CNFIGSSP builds a configuration
        # member from the master configuration, adds the utilities and RPG II,
        # and applies the additional programming support.
        step("converting the licensed-program diskettes")
        product_images = {}
        tree = os.path.join(os.environ["SIM36_SSP51_MEDIA"], "S36-5.25")
        for label, (name, unreadable) in PRODUCT_DISKETTES.items():
            cmd = [sys.executable, os.path.join(ROOT, "tools", "imd2flat.py"), "-o", flat]
            if unreadable:
                cmd.append("--allow-bad")
            done = subprocess.run(cmd + [os.path.join(tree, name)], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.PIPE, text=True)
            zeroed = re.findall(r"warning: (\d+/\d+/\d+) unreadable", done.stderr)
            check("%s converts with %s zero-filled" % (name, ", ".join(unreadable) or "no sector"),
                  done.returncode == 0 and zeroed == unreadable, done.stderr[-500:])
            product_images[label] = image(os.path.splitext(os.path.basename(name))[0])

        def enter(predicate, what, timeout=120):
            w1.press("Enter", wait_invite=120)
            return wait_screen(predicate, what, timeout)

        step("CNFIGSSP: a configuration member from the master configuration")
        w1.type_into("Cmd1-Resume job", "CNFIGSSP")
        enter(lambda s: "CNFIGSSP  -  MAIN MENU" in s, "the CNFIGSSP main menu")
        w1.type_at(16, 16, "2")
        enter(lambda s: "CONFIGURATION MEMBER DEFINITION" in s and "- NEW" not in s, "the member definition")
        enter(lambda s: "CONFIGURATION MEMBER DEFINITION - NEW" in s, "the new member panel")
        w1.type_into("Option", "2")
        screen = enter(lambda s: "CONFIGURATION MEMBER DESCRIPTION" in s, "the member description")
        # SSP proposes the 5364's installed main storage, 1024K, from the
        # page count at 0841; the guide accepts it.
        check("CNFIGSSP proposes 1024K of main storage", "1024" in visible_rows(w1.screen)[6], screen)
        enter(lambda s: "CONFIGURATION MEMBER MENU" in s, "the member menu")
        w1.type_into("Option", "2")
        enter(lambda s: "19.0" in s and "PROGRAMMING SUPPORT" in s, "the utilities panel")
        for row in (8, 9, 10, 11, 12):   # DFU, WSU, SEU, SEU formats, SDA
            w1.type_at(row, 67, "+")
        enter(lambda s: "19.1" in s and "RPG II" in s, "the languages panel")
        w1.type_at(8, 67, "+")             # RPG II
        screen = enter(lambda s: "19.2" in s, "the next programming support panel")
        for _ in range(12):
            if "CONFIGURATION MEMBER MENU" in screen:
                break
            before = w1.generation
            w1.press("Enter", wait_invite=120)
            w1.wait_for_change(timeout=60, since=before)
            screen = wait_screen(lambda s: "PROGRAMMING SUPPORT" in s or "ONLINE INFORMATION" in s or
                                 "CONFIGURATION MEMBER MENU" in s, "the next panel")
        w1.type_into("Option", "5")
        screen = enter(lambda s: "Configuration member has been saved." in s, "the saved member")
        check("CNFIGSSP saves the configuration member", "Configuration member has been saved." in screen, screen)
        w1.type_at(16, 16, "12")
        enter(lambda s: "CONFIGURATION MEMBER DEFINITION" in s, "the member to apply")
        enter(lambda s: "CHANGE MASTER CONFIGURATION" in s, "the change master configuration panel")
        w1.type_at(3, 67, "2")             # additional programming support
        w1.press("Enter", wait_invite=120)

        # SSP now asks for each diskette by label and volume (SYS-3725), and
        # retries a changed diskette by itself: an operator-visible SYS-2176
        # "drive not ready" is a failure.
        step("applying the configuration")
        product_requests = []
        seen = set()
        deadline = time.time() + 1200
        while True:
            if time.time() > deadline:
                raise TimeoutError("the licensed-program install did not finish:\n%s"
                                   % "\n".join(visible_rows(w1.screen)))
            if emu.poll() is not None or stopped(mark):
                raise RuntimeError("the machine stopped during the install:\n%s" % monitor_text(mark)[-3000:])
            if not w1.invited.wait(2):
                continue
            w1.settle(quiet=1.5, timeout=60)
            if not w1.invited.is_set():
                continue
            rows = visible_rows(w1.screen)
            seen.update(r.strip() for r in rows)
            options = [r for r in rows if re.search(r"SYS-\d{4}\s+Options", r)]
            if options and "SYS-3725" in options[-1]:
                labels = re.findall(r"Diskette label and volume number are \.+ (\S+, \d+)", "\n".join(rows))
                wanted = labels[-1] if labels else None
                product_requests.append(wanted)
                step("SSP asks for %s" % wanted)
                if wanted not in product_images:
                    break
                insert(product_images[wanted])
                w1.type_at(23, 3, "0")
                w1.press("Enter", wait_invite=60)
                continue
            if options or "Do you want a printout" in "\n".join(rows):
                break
        screen = "\n".join(visible_rows(w1.screen))
        check("SSP asks for SSP volume 11, the utilities and RPG II",
              product_requests == EXPECTED_PRODUCT_REQUESTS, repr(product_requests))
        check("no diskette is reported not ready", not any("SYS-2176" in r for r in seen), screen)
        for message in INSTALLED_MESSAGES:
            check("CNFIGSSP reports '%s'" % message, message in seen, screen)
        check("CNFIGSSP offers the configuration printout", "Do you want a printout" in screen, screen)
        w1.type_at(23, 3, "N")
        screen = enter(lambda s: "special PTF diskette" in s, "the PTF diskette question")
        w1.type_at(23, 3, "N")
        screen = enter(lambda s: "Press the ENTER key in order to IPL from disk" in s, "the configuration end")
        check("CNFIGSSP completes the configuration", "System configuration complete" in screen, screen)
        w1.type_at(23, 3, "")
        w1.press("Enter", wait_invite=60)
        deadline = time.time() + 300
        while time.time() < deadline and not machine_stopped():
            time.sleep(2)
        check("SSP stops the machine for the IPL", machine_stopped())

        # 8. IPL, enter an RPG II program with SEU, compile it and run it.
        step("IPL after the install")
        mark = len(transcript)
        ipl_from_disk()
        screen = sign_on("121787")
        check("sign-on after the install reaches MAIN", "Main System/36 help menu" in screen, screen)
        printed = len(transcript)
        w1.type_into("Cmd1-Resume job", "CATALOG")
        w1.press("Enter", wait_invite=120)
        out = printed_since(printed, "END OF VTOC DISPLAY", "the VTOC")
        for library in ("#DFULIB", "#RPGLIB", "#SDALIB", "#SEULIB", "#WSULIB"):
            check("CATALOG lists %s" % library, re.search(r"%s\s+LIBRARY" % library, out) is not None, out[-2000:])

        step("BLDLIBR TESTLIB and SEU HELLO")
        w1.type_into("Cmd1-Resume job", "BLDLIBR TESTLIB,40")
        w1.press("Enter", wait_invite=120)
        wait_screen(lambda s: "Ready for option number or command" in s, "MAIN after BLDLIBR", 120)

        def seu_and_compile(member):
            w1.type_into("Cmd1-Resume job", "SEU %s,R,,,TESTLIB" % member)
            w1.press("Enter", wait_invite=120)
            wait_screen(lambda s: "Enter or update statement number" in s and "0001.00" in s, "SEU %s" % member, 120)
            for n, columns in enumerate(RPG_SOURCE, start=2):
                w1.type_at(8, 2, statement(columns))
                w1.press("Enter", wait_invite=60)
                wait_screen(lambda s, n=n: "%04d.00" % n in s, "SEU statement %d" % n, 60)
            w1.press("F7", wait_invite=60)
            wait_screen(lambda s: "END OF JOB OPTION MENU" in s, "the SEU end-of-job menu", 60)
            w1.type_at(21, 61, "1")
            enter(lambda s: "END OF JOB" in s and "Member name" in s, "the SEU end-of-job panel", 60)
            enter(lambda s: "Ready for option number or command" in s, "MAIN after SEU", 120)

            step("RPGC %s" % member)
            printed = len(transcript)
            w1.type_into("Cmd1-Resume job", "RPGC %s,TESTLIB" % member)
            w1.press("Enter", wait_invite=120)
            out = printed_since(printed, "OVERLAY LINKAGE EDITOR", "the link edit", 600)
            wait_screen(lambda s: "Ready for option number or command" in s, "MAIN after RPGC", 300)
            check("RPGC compiles %s" % member, "E N D  O F  C O M P I L E" in out, out[-3000:])
            check("the compile of %s has no terminal errors" % member, re.search(r"RPG-\d{4}\s+T\s", out) is None,
                  out[-3000:])
            check("the overlay linkage editor links %s" % member, "OVERLAY LINKAGE EDITOR" in out, out[-3000:])

        seu_and_compile("HELLO")

        step("running HELLO")
        printed = len(transcript)
        w1.type_into("Cmd1-Resume job", "// LOAD HELLO,TESTLIB")
        w1.press("Enter", wait_invite=120)
        wait_screen(lambda s: "// LOAD HELLO,TESTLIB" in s and "Input-Output" in s, "the OCL input", 60)
        w1.type_at(23, 3, "// RUN")
        w1.press("Enter", wait_invite=120)
        out = printed_since(printed, "printer 0.1: HELLO", "HELLO on the printer", 120)
        check("HELLO prints HELLO", re.search(r"^printer 0\.1: HELLO\s*$", out, re.M) is not None, out[-2000:])
        check("the machine did not stop", not stopped(mark), monitor_text(mark)[-2000:])

        # Every display output takes an area from the work station work space
        # that the controller gives back when the next output starts.  Without
        # that, a few SEU and RPGC jobs used up the 32 KB space and the next
        # one stopped the machine with a protection check in #WDDA/#WDDB.
        for n in range(2, 2 + REPEATED_JOBS):
            step("SEU and RPGC, job %d of %d" % (n, 1 + REPEATED_JOBS))
            seu_and_compile("HELLO%d" % n)
        check("the machine did not stop after %d SEU and RPGC jobs" % (1 + REPEATED_JOBS), not stopped(mark),
              monitor_text(mark)[-2000:])

        # A long SEU session.  SEU keeps the member in a work file on disk and
        # reads it back with SVC 51 into translated storage as the member
        # grows; display output uses the work station work space.  A space
        # that ran out once stopped the machine here with "SVC not serviced:
        # SVC 51".  Enter the statements, save, reopen the member and read
        # every statement back off the screen.
        step("SEU: a long session of %d statements" % LONG_SEU_STATEMENTS)
        w1.type_into("Cmd1-Resume job", "SEU LONG,R,,,TESTLIB")
        w1.press("Enter", wait_invite=120)
        wait_screen(lambda s: "Enter or update statement number" in s and "0001.00" in s, "SEU LONG", 120)
        for n in range(1, LONG_SEU_STATEMENTS + 1):
            w1.type_at(8, 2, statement([(6, "C"), (7, LONG_SEU_TEXT % n)]))
            w1.press("Enter", wait_invite=60)
            wait_screen(lambda s, n=n: "%04d.00" % (n + 1) in s, "SEU LONG statement %d" % (n + 1), 60)
        w1.press("F7", wait_invite=60)
        wait_screen(lambda s: "END OF JOB OPTION MENU" in s, "the SEU end-of-job menu", 60)
        w1.type_at(21, 61, "1")
        enter(lambda s: "END OF JOB" in s and "Member name" in s, "the SEU end-of-job panel", 60)
        enter(lambda s: "Ready for option number or command" in s, "MAIN after SEU LONG", 120)
        step("SEU: reopen LONG and read it back")
        w1.type_into("Cmd1-Resume job", "SEU LONG,R,,,TESTLIB")
        w1.press("Enter", wait_invite=120)
        wait_screen(lambda s: "Enter or update statement number" in s and "0001.00" in s, "SEU LONG reopened", 120)
        shown = {}
        for _ in range(LONG_SEU_STATEMENTS // 10 + 2):
            for row in visible_rows(w1.screen):
                found = re.match(r"\s*(\d{4})\.00  (.*)$", row)
                if found:
                    shown[int(found.group(1))] = found.group(2).strip()
            if shown and max(shown) >= LONG_SEU_STATEMENTS:
                break
            before = w1.generation
            w1.press("RollUp", wait_invite=60)
            w1.wait_for_change(timeout=60, since=before)
            wait_screen(lambda s: "Enter or update statement number" in s, "SEU LONG after a roll", 60)
        wrong = [n for n in range(1, LONG_SEU_STATEMENTS + 1) if shown.get(n) != "C" + LONG_SEU_TEXT % n]
        check("SEU reads back all %d statements of LONG" % LONG_SEU_STATEMENTS, not wrong and
              max(shown) == LONG_SEU_STATEMENTS, "missing or wrong: %r" % wrong[:10])
        w1.press("F7", wait_invite=60)
        wait_screen(lambda s: "END OF JOB OPTION MENU" in s, "the SEU end-of-job menu", 60)
        w1.type_at(21, 61, "5")            # end of job, member not replaced
        screen = enter(lambda s: "Ready for option number or command" in s or ("END OF JOB" in s and "Member name" in s),
                       "the end of the second SEU LONG", 120)
        if "Ready for option number or command" not in screen:
            enter(lambda s: "Ready for option number or command" in s, "MAIN after the second SEU LONG", 120)
        check("the machine did not stop in the long SEU session", not stopped(mark), monitor_text(mark)[-2000:])

        # 9. IDDU: a second CNFIGSSP pass on the configuration member the
        # first one saved.
        step("converting the IDDU diskettes")
        subprocess.run([sys.executable, os.path.join(ROOT, "tools", "imd2flat.py"), "-o", flat] +
                       [os.path.join(tree, "SSP-5.1", "SSP51-%s.IMD" % v) for v in IDDU_VOLUMES],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        step("CNFIGSSP: add IDDU to the configuration member")
        w1.type_into("Cmd1-Resume job", "CNFIGSSP")
        enter(lambda s: "CNFIGSSP  -  MAIN MENU" in s, "the CNFIGSSP main menu")
        w1.type_at(16, 16, "2")
        enter(lambda s: "CONFIGURATION MEMBER DEFINITION" in s, "the member definition")
        enter(lambda s: "CONFIGURATION MEMBER DESCRIPTION" in s, "the member description")
        enter(lambda s: "CONFIGURATION MEMBER MENU" in s, "the member menu")
        w1.type_into("Option", "2")
        screen = enter(lambda s: "19.0" in s and "PROGRAMMING SUPPORT" in s, "the utilities panel")
        for _ in range(12):
            if "20.1" in screen and "IDDU" in screen:
                break
            before = w1.generation
            w1.press("Enter", wait_invite=120)
            w1.wait_for_change(timeout=60, since=before)
            screen = wait_screen(lambda s: "PROGRAMMING SUPPORT" in s, "the next programming support panel")
        check("CNFIGSSP offers IDDU on panel 20.1", "20.1" in screen and "IDDU" in screen, screen)
        w1.type_at(13, 67, "+")            # IDDU
        w1.type_at(14, 67, "+")            # online information for IDDU
        enter(lambda s: "CONFIGURATION MEMBER MENU" in s, "the member menu")
        w1.type_into("Option", "5")
        screen = enter(lambda s: "Configuration member has been saved." in s, "the saved member")
        w1.type_at(16, 16, "12")
        enter(lambda s: "CONFIGURATION MEMBER DEFINITION" in s, "the member to apply")
        enter(lambda s: "CHANGE MASTER CONFIGURATION" in s, "the change master configuration panel")
        w1.type_at(3, 67, "2")
        w1.press("Enter", wait_invite=120)

        # STUP runs past the end of volume 07: SSP asks for the next volume
        # with SYS-1485 and goes on with 08 once it is in the drive.  The
        # change makes the drive not ready until SSP recalibrates it, which
        # SSP does itself, so no SYS-2176 reaches the operator.  Anything
        # else that stops the install, SYS-2176 and SYS-9101 from RESTFLDR
        # among them, fails the gate.
        step("applying the configuration")
        iddu_requests = []
        seen = set()
        last_volume = None
        deadline = time.time() + 1200
        while True:
            if time.time() > deadline:
                raise TimeoutError("the IDDU install did not finish:\n%s" % "\n".join(visible_rows(w1.screen)))
            if emu.poll() is not None or stopped(mark):
                raise RuntimeError("the machine stopped during the IDDU install:\n%s" % monitor_text(mark)[-3000:])
            if not w1.invited.wait(2):
                continue
            w1.settle(quiet=1.5, timeout=60)
            if not w1.invited.is_set():
                continue
            rows = visible_rows(w1.screen)
            seen.update(r.strip() for r in rows)
            options = [r for r in rows if re.search(r"SYS-\d{4}\s+Options", r)]
            if options and "SYS-3725" in options[-1]:
                labels = re.findall(r"Diskette label and volume number are \.+ (\S+, \d+)", "\n".join(rows))
                wanted = labels[-1] if labels else None
                iddu_requests.append(wanted)
                step("SSP asks for %s" % wanted)
                if wanted not in EXPECTED_IDDU_REQUESTS:
                    break
                last_volume = int(wanted.split(", ")[1])
                insert(image("SSP51-%02d" % last_volume))
                w1.type_at(23, 3, "0")
                w1.press("Enter", wait_invite=60)
                continue
            if options and "SYS-1485" in options[-1] and last_volume == 7:
                step("SSP asks for the next volume, 08")
                last_volume = 8
                insert(image("SSP51-08"))
                w1.type_at(23, 3, "0")
                w1.press("Enter", wait_invite=60)
                continue
            if options or "Do you want a printout" in "\n".join(rows):
                break
        screen = "\n".join(visible_rows(w1.screen))
        check("SSP asks for SSP volumes 07, 09, 04 and 10", iddu_requests == EXPECTED_IDDU_REQUESTS, repr(iddu_requests))
        check("no diskette is reported not ready after the volume change",
              not any("SYS-2176" in r for r in seen), screen)
        check("RESTFLDR restores the compressed files", not any("SYS-9101" in r for r in seen), screen)
        for message in IDDU_MESSAGES:
            check("CNFIGSSP reports '%s'" % message, message in seen, screen)
        check("CNFIGSSP offers the configuration printout", "Do you want a printout" in screen, screen)
        w1.type_at(23, 3, "N")
        screen = enter(lambda s: "special PTF diskette" in s or "IPL from disk" in s, "the end of the configuration")
        if "special PTF diskette" in screen:
            w1.type_at(23, 3, "N")
            screen = enter(lambda s: "Press the ENTER key in order to IPL from disk" in s, "the configuration end")
        check("CNFIGSSP completes the IDDU configuration", "System configuration complete" in screen, screen)
        w1.type_at(23, 3, "")
        w1.press("Enter", wait_invite=60)
        deadline = time.time() + 300
        while time.time() < deadline and not machine_stopped():
            time.sleep(2)
        check("SSP stops the machine for the IPL", machine_stopped())

        step("IPL after the IDDU install, and IDDU")
        mark = len(transcript)
        ipl_from_disk()
        screen = sign_on("121887")
        check("sign-on after the IDDU install reaches MAIN", "Main System/36 help menu" in screen, screen)
        w1.type_into("Cmd1-Resume job", "IDDU")
        w1.press("Enter", wait_invite=120)
        screen = wait_screen(lambda s: "Use the interactive data definition utility (IDDU)" in s, "the IDDU menu", 300)
        check("IDDU shows its menu", "Work with field, format, and file definitions" in screen, screen)
        # Option 1 runs the utility on #USERDCT, the dictionary RESTFLDR
        # expanded from SSP51-09; its field definitions panel opens it.
        w1.type_into("Cmd1-Resume job", "1")
        w1.press("Enter", wait_invite=120)
        screen = wait_screen(lambda s: "SELECT DEFINITION TYPE" in s, "IDDU's definition type panel", 300)
        check("IDDU works with the dictionary #USERDCT", "#USERDCT" in screen, screen)
        w1.type_into("Type of definition", "1")
        w1.press("Enter", wait_invite=120)
        screen = wait_screen(lambda s: "SELECT DEFINITION TYPE" not in s, "IDDU's field definitions", 300)
        step("IDDU field definitions:\n" + screen)
        check("IDDU opens the field definitions of #USERDCT",
              "#USERDCT" in screen and re.search(r"SYS-\d{4}|IDU-\d{4}", screen) is None, screen)
        check("the machine did not stop after the IDDU install", not stopped(mark), monitor_text(mark)[-2000:])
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
    print("PASS: SSP 5.1 generated from the install media, installed the utilities and RPG II, ran an RPG program, "
          "and installed and ran IDDU")
    return 0


if __name__ == "__main__":
    sys.exit(main())
