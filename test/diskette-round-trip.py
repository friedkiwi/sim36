#!/usr/bin/env python3
"""SSP formats a blank diskette, writes data sets to it and reads them back.

Needs an SSP volume (test/gate-volume.sh: a volume built by autoinstall, or
SIM36_VOLUME; attached overlay); exits 77 without one.  The diskette is a
zero-filled 8-inch image made here, and the library, procedure and disk file
it carries are made on the guest first (test/gate_content.py), so nothing
from IBM media is involved.  With SIM36_DISKETTE set to an IBM-written diskette
image the round trip is repeated on a private copy of it as well (without
the format step, so the copy keeps its own files).

On SSP's own command line (W2):
  BLDLIBR, SEU, FROMLIBR ...,F1         the library SIM36LIB, its procedure
                                        SIM36PRC and the disk file SIM36FIL
  INIT NEWVOL,SIM36GT,FORMAT2           the drive formats the blank image
  FROMLIBR SIM36PRC,PROC,SIM36SAV,I1,1,...
                                        a library member to diskette
  SAVE SIM36FIL,1,,...                  a disk file to diskette
  TOLIBR SIM36SAV,I1,,REPLACE,SIM36LIB  back to the library
  DELETE SIM36FIL,F1 / RESTORE SIM36FIL the disk file back from diskette
Every step must end without a SYS- message (SYS-2038, "Incorrect diskette
vol label for this system", was the symptom of the label-track overwrite),
and the label track must hold the volume label, the two HDR1 labels and
nothing but deleted labels after them.
"""
import os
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
import gate_content  # noqa: E402

failures = []
EIGHT_INCH_2D_1024 = 1255168
SAVED = "SIM36SAV"   # the diskette file FROMLIBR writes the procedure to


def check(name, condition, detail=""):
    print("%s: %s" % ("PASS" if condition else "FAIL", name))
    if not condition:
        failures.append(name)
        if detail:
            print(detail)


def labels(path):
    """The 128-byte labels of cylinder 0 (head 0, then both halves of every
    head-1 sector), decoded."""
    with open(path, "rb") as f:
        data = f.read(26 * 128 + 26 * 256)
    head0 = [data[i * 128:(i + 1) * 128].decode("cp037") for i in range(26)]
    head1 = []
    for i in range(26):
        sector = data[26 * 128 + i * 256:26 * 128 + (i + 1) * 256]
        head1 += [sector[:128].decode("cp037"), sector[128:].decode("cp037")]
    return head0, head1


def round_trip(floppy, volid, do_format):
    from tn5250drive import Session

    template = os.path.join(os.path.dirname(floppy), "machine.sim.in")
    with open(os.path.join(HERE, "default-machine.sim.in")) as f:
        text = f.read()
    with open(template, "w") as f:
        f.write(text + "attach diskette0 %s\n" % sim36env.monitor_path(floppy))
    config = sim36env.default_config(template)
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

    def idle(seconds=30):
        mark = len(transcript)
        command("wait idle %d" % seconds)
        deadline = time.time() + seconds + 30
        with changed:
            while not any("wait: " in line for line in transcript[mark:]):
                left = deadline - time.time()
                if left <= 0:
                    raise TimeoutError("the monitor never answered 'wait idle'\n" + "".join(transcript[-40:]))
                changed.wait(min(left, 0.25))

    sessions = []
    try:
        command("set machine ipl-type unattend")
        command("ipl")
        idle(90)
        for station, user in ((0, "YVANJ"), (1, "YVANJ2")):
            session = Session(2300, name="W%d" % (station + 1)).connect(timeout=25)
            sessions.append(session)
            session.wait_for_text("Connect to workstation", timeout=20)
            session.type_into("Connect to workstation", "0.%d" % station)
            session.press("Enter")
            session.wait_for_text("SIGN ON", timeout=60)
            session.type_into("User ID", user)
            session.fill_ipl_date_time()
            idle(30)
            session.press("Enter")
            session.wait_for_main(timeout=90)
        w2 = sessions[1]
        idle(30)

        operator = gate_content.Operator(w2, idle)
        enter = operator.enter
        run = operator.run
        gate_content.make_library(operator)
        # LISTFILE at the end lists on the system list device: the display,
        # as on the console (a volume from autoinstall prints from the other
        # stations, on the system printer at 1.0).
        message, screen = run("SYSLIST CRT")
        check("SYSLIST CRT ends without a message", message is None, screen)

        if do_format:
            message, screen = run("INIT %s,SIM36GT,FORMAT2" % volid, {"SYS-1675": "0"})
            check("INIT FORMAT2 ends without a message", message is None, screen)
            head0, _ = labels(floppy)
            check("INIT wrote the volume label", head0[6].startswith("VOL1" + volid) and head0[6][75] == "3", head0[6])
            check("the image keeps the 8-inch 2D 1024-byte length", os.path.getsize(floppy) == EIGHT_INCH_2D_1024)
            # INIT writes every primary data cylinder after formatting; the
            # alternate cylinder 76 keeps the format fill, so it shows the
            # drive formatted the zero-filled image.
            with open(floppy, "rb") as f:
                f.seek(EIGHT_INCH_2D_1024 - 2 * 8 * 1024)
                alternate = f.read()
            check("the drive formatted the image (cylinder 76 holds the format fill F6)",
                  alternate == b"\xf6" * len(alternate))

        message, screen = run("FROMLIBR %s,PROC,%s,I1,1,%s,%s" % (gate_content.PROCEDURE, SAVED, volid,
                                                                  gate_content.LIBRARY))
        check("FROMLIBR ends without a message", message is None, screen)
        message, screen = run("SAVE %s,1,,%s" % (gate_content.FILE, volid))
        check("SAVE ends without a message", message is None, screen)

        head0, head1 = labels(floppy)
        names = [label[5:22].strip() for label in head0[7:] if label.startswith("HDR1")]
        check("the label track names %s and %s" % (SAVED, gate_content.FILE),
              SAVED in names and gate_content.FILE in names, repr(names))
        rest = [label for label in head0[7:] + head1 if not label.startswith("HDR1")]
        check("every other label slot is a deleted label",
              all(label.startswith("D") for label in rest), "\n".join(repr(x[:40]) for x in rest if x[0] != "D"))

        message, screen = run("TOLIBR %s,I1,,REPLACE,%s" % (SAVED, gate_content.LIBRARY))
        check("TOLIBR ends without a message (no SYS-2038)", message is None, screen)
        message, screen = run("DELETE %s,F1" % gate_content.FILE)
        check("DELETE ends without a message", message is None, screen)
        message, screen = run("RESTORE %s" % gate_content.FILE)
        check("RESTORE ends without a message (no SYS-2038)", message is None, screen)
        if do_format:
            # The operator changes diskettes between jobs: SSP rewrites
            # label record 3 for each job, so the next job just uses the
            # diskette now in the drive.
            second = os.path.join(os.path.dirname(floppy), "second.img")
            with open(second, "wb") as f:
                f.truncate(EIGHT_INCH_2D_1024)
            command("eject diskette0")
            command("attach diskette0 %s" % sim36env.monitor_path(second))
            idle(30)
            message, screen = run("INIT SECOND,SIM36GT,FORMAT2")
            check("INIT on a diskette changed between jobs ends without a message", message is None, screen)
            head0, _ = labels(second)
            check("the changed diskette got its own volume label", head0[6].startswith("VOL1SECOND"), head0[6])
        operator.type_at_cursor("LISTFILE %s" % gate_content.FILE)
        deadline = time.time() + 60
        if enter(60):
            # The procedure's status display ("LISTFILE procedure is running")
            # can come before the listing: wait past it.
            while time.time() < deadline:
                idle(30)
                w2.settle(0.5, 5)
                if "procedure is running" not in w2.screen.text():
                    break
        check("the restored file is on disk", "Filename - " + gate_content.FILE in w2.screen.text(),
              w2.screen.text())
        text = "".join(transcript)
        check("no processor check", "CHECK [" not in text, "".join(transcript[-40:]))
    finally:
        for session in sessions:
            session.close()
        try:
            command("quit")
        except OSError:
            pass
        try:
            proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            proc.kill()
        os.unlink(config)


def main():
    sim36env.volume()   # exits 77 without SIM36_VOLUME
    with tempfile.TemporaryDirectory(prefix="sim36-dskt-") as tmp:
        blank = os.path.join(tmp, "blank", "blank.img")
        os.makedirs(os.path.dirname(blank))
        with open(blank, "wb") as f:
            f.truncate(EIGHT_INCH_2D_1024)
        print("-- a zero-filled 8-inch image")
        round_trip(blank, "NEWVOL", True)
        ibm = os.environ.get("SIM36_DISKETTE", "")
        if ibm:
            copy = os.path.join(tmp, "ibm", "copy.img")
            os.makedirs(os.path.dirname(copy))
            shutil.copyfile(ibm, copy)
            with open(copy, "rb") as f:
                f.seek(6 * 128 if f.read(26 * 128)[6 * 128:6 * 128 + 4] == b"\xe5\xd6\xd3\xf1" else 6 * 256)
                volid = f.read(10)[4:10].decode("cp037").strip()
            print("-- a copy of %s (volume %s)" % (ibm, volid))
            round_trip(copy, volid, False)
    print("%d failed" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
