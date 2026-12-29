#!/usr/bin/env python3
"""SSP against a write-protected diskette.

Needs an SSP volume (test/gate-volume.sh: a volume built by autoinstall, or
SIM36_VOLUME; attached overlay); exits 77 without one.  The diskette is made
here with the monitor's `create` command and gets one library member from
FROMLIBR while it is writable.  The library SIM36LIB, its procedure SIM36PRC
and the disk file SIM36FIL are made on the guest first (test/gate_content.py),
so nothing from IBM media is involved.

A read-only diskette (`attach diskette0 <img> ro`, or `set diskette0
readonly` before `attach diskette0`) is SIM/36's write-protect tab.  The diskette driver
answers every write that reaches a protected diskette with completion 45,
and SSP handles it: the record 3 write at the start of each diskette job
(#CSVJ) gets 45, SSP reads record 3 back and notes the diskette is
protected, and each command then shows its own message with options 1
(retry), 2 (end the job step) and 3 (cancel).  On the system console (W1):

  SAVE SIM36FIL,1,,IBMIRD         SYS-1468 Cannot output to a write
                                  protected diskette; option 3
  DELETE SIM36SAV,I1              SYS-2042 Cannot delete from a write
                                  protected diskette; option 2
  INIT IBMIRD,SIM36GT,FORMAT2     SYS-1675 (active files) option 0, then
                                  SYS-2081, a write-protect message; option 3
  TOLIBR SIM36SAV,I1,,REPLACE,... reads the protected diskette: no message
  SAVE SIM36FIL,1,,IBMIRD         SYS-1468; the operator makes the diskette
                                  writable (`attach diskette0 <img> rw`)
                                  and answers 1: the SAVE completes

The image must stay byte-for-byte unchanged while it is protected, and the
machine must never stop.
"""
import hashlib
import os
import re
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
VOLID = "IBMIRD"   # the volume the monitor's create command labels
SAVED = "SIM36SAV"  # the diskette file FROMLIBR writes the procedure to


def check(name, condition, detail=""):
    print("%s: %s" % ("PASS" if condition else "FAIL", name))
    if not condition:
        failures.append(name)
        if detail:
            print(detail)


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def label_names(path):
    with open(path, "rb") as f:
        data = f.read(26 * 128)
    labels = [data[i * 128:(i + 1) * 128].decode("cp037") for i in range(26)]
    return [label[5:22].strip() for label in labels[7:] if label.startswith("HDR1")]


def message_of(screen):
    return next((word for word in screen.split() if word.startswith("SYS-")), None)


def tail(lines, count=40):
    return "".join(lines[-count:])


def gate(floppy):
    from tn5250drive import Session

    template = os.path.join(os.path.dirname(floppy), "machine.sim.in")
    with open(os.path.join(HERE, "default-machine.sim.in")) as f:
        text = f.read()
    with open(template, "w") as f:
        f.write(text)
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
                    raise TimeoutError("the monitor never answered 'wait idle'\n" + tail(transcript))
                changed.wait(min(left, 0.25))

    def monitor(line):
        mark = len(transcript)
        command(line)
        idle(30)
        return "".join(transcript[mark:])

    session = None
    try:
        command("set machine ipl-type unattend")
        command("ipl")
        idle(90)
        # The system console: SSP shows a job's diskette messages on the
        # console when the job runs there.
        session = Session(2300, name="W1").connect(timeout=25)
        session.wait_for_text("Connect to workstation", timeout=20)
        session.type_into("Connect to workstation", "0.0")
        session.press("Enter")
        session.wait_for_text("SIGN ON", timeout=60)
        session.type_into("User ID", "YVANJ")
        session.fill_ipl_date_time()
        idle(30)
        session.press("Enter")
        session.wait_for_main(timeout=90)
        idle(30)
        operator = gate_content.Operator(session, idle)
        gate_content.make_library(operator)

        def settle():
            idle(30)
            session.settle(0.5, 5)
            return session.screen.text()

        def wait_end(timeout=300):
            deadline = time.time() + timeout
            while time.time() < deadline:
                screen = settle()
                message = message_of(screen)
                if message is not None:
                    return message, screen
                if "Ready for option number or command" in screen and "procedure is running" not in screen:
                    return None, screen
                if proc.poll() is not None:
                    break
            return "TIMEOUT", session.screen.text()

        def enter(timeout=300):
            # The keyboard stays locked from the Enter until SSP has taken
            # the input and sends its next read.  Until then the screen is the
            # one from before the Enter, and 'wait idle' can answer before
            # the guest has even seen the key.
            session.press("Enter")
            try:
                session.wait_for_invite(timeout)
            except TimeoutError:
                return "TIMEOUT", session.screen.text()
            return wait_end(timeout)

        def run(line):
            operator.type_at_cursor(line)
            return enter()

        def answer(option):
            session._type(session.screen.input_fields()[0], option)
            return enter()

        out = monitor("create diskette0 %s 8 1024 --yes" % sim36env.monitor_path(floppy))
        out += monitor("show diskette0")
        check("the monitor made a writable diskette", "access      read-write" in out and "diskette drive:" in out, out)
        message, screen = run("FROMLIBR %s,PROC,%s,I1,1,%s,%s" % (gate_content.PROCEDURE, SAVED, VOLID,
                                                               gate_content.LIBRARY))
        check("FROMLIBR to the writable diskette ends without a message", message is None, screen)
        check("FROMLIBR wrote %s" % SAVED, SAVED in label_names(floppy), repr(label_names(floppy)))

        # The tab is set while the diskette is out of the drive.
        monitor("eject diskette0")
        monitor("set diskette0 readonly")
        out = monitor("attach diskette0 %s" % sim36env.monitor_path(floppy))
        out += monitor("show diskette0")
        check("the diskette is attached read-only, shown as write-protected",
              "access      read-only" in out, out)
        before = digest(floppy)
        mark = len(transcript)

        message, screen = run("SAVE %s,1,,%s" % (gate_content.FILE, VOLID))
        check("SAVE to the protected diskette: SYS-1468, options 1 2 3",
              message == "SYS-1468" and "write protected diskette" in screen and "Options ( 123 )" in screen, screen)
        message, screen = answer("3")
        check("option 3 cancels the SAVE", message is None, screen)

        message, screen = run("DELETE %s,I1" % SAVED)
        check("DELETE on the protected diskette: SYS-2042 Cannot delete from a write protected diskette",
              message == "SYS-2042" and "write protected diskette" in screen, screen)
        message, screen = answer("2")
        check("option 2 ends the DELETE job step", message is None, screen)

        message, screen = run("INIT %s,SIM36GT,FORMAT2" % VOLID)
        if message == "SYS-1675":
            message, screen = answer("0")
        print("INIT on the protected diskette: %s" % message)
        check("INIT on the protected diskette shows a write-protect message",
              message not in (None, "TIMEOUT") and "write protected" in screen, screen)
        if message not in (None, "TIMEOUT"):
            message, screen = answer("3")
            check("option 3 cancels the INIT", message is None, screen)

        message, screen = run("TOLIBR %s,I1,,REPLACE,%s" % (SAVED, gate_content.LIBRARY))
        check("TOLIBR reads the protected diskette without a message", message is None, screen)

        check("the protected image is unchanged", digest(floppy) == before)
        out = monitor("show diskette0")
        check("the drive answered the writes 45", "write requests answered 45, nothing written" in out, out)
        answered = re.search(r"write-protected: (\d+) write requests", out)
        check("the protected writes were answered 45, not refused with a stop",
              answered is not None and int(answered.group(1)) > 0 and proc.poll() is None
              and "CHECK [" not in "".join(transcript[mark:]), tail(transcript))

        # The operator's way out: make the diskette writable and retry.
        message, screen = run("SAVE %s,1,,%s" % (gate_content.FILE, VOLID))
        check("SAVE again: SYS-1468", message == "SYS-1468", screen)
        monitor("eject diskette0")
        monitor("attach diskette0 %s rw" % sim36env.monitor_path(floppy))
        message, screen = answer("1")
        check("option 1 retries the SAVE on the now writable diskette", message is None, screen)
        check("the SAVE wrote %s" % gate_content.FILE, gate_content.FILE in label_names(floppy),
              repr(label_names(floppy)))

        text = "".join(transcript)
        check("no processor check or machine stop", "CHECK [" not in text and proc.poll() is None, tail(transcript))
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
        os.unlink(config)


def main():
    sim36env.volume()   # exits 77 without SIM36_VOLUME
    with tempfile.TemporaryDirectory(prefix="sim36-dskwp-") as tmp:
        gate(os.path.join(tmp, "wprot.img"))
    print("%d failed" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
