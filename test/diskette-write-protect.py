#!/usr/bin/env python3
"""SSP 7.5 against a write-protected diskette.

Needs SIM36_VOLUME (an SSP 7.5 volume, attached overlay); exits 77 without
it.  The diskette is made here with the monitor's `create` command and gets
one library member from FROMLIBR while it is writable; nothing from IBM
media is involved.

A read-only diskette (`attach diskette0 <img> ro`, or `set diskette0
readonly` before `diskette insert`) is SIM/36's write-protect tab.  The diskette driver
answers every write that reaches a protected diskette with completion 45,
and SSP handles it: the record 3 write at the start of each diskette job
(#CSVJ) gets 45, SSP reads record 3 back and notes the diskette is
protected, and each command then shows its own message with options 1
(retry), 2 (end the job step) and 3 (cancel).  On the system console (W1):

  SAVE EDITPROF,1,,IBMIRD         SYS-1468 Cannot output to a write
                                  protected diskette; option 3
  DELETE SAVPRC,I1                SYS-2042 Cannot delete from a write
                                  protected diskette; option 2
  INIT IBMIRD,SIM36GT,FORMAT2     SYS-1675 (active files) option 0, then
                                  SYS-2081, a write-protect message; option 3
  TOLIBR SAVPRC,I1,,REPLACE,...   reads the protected diskette: no message
  SAVE EDITPROF,1,,IBMIRD         SYS-1468; the operator makes the diskette
                                  writable (`attach diskette0 <img> rw`)
                                  and answers 1: the SAVE completes

The image must stay byte-for-byte unchanged while it is protected, and the
machine must never stop.
"""
import hashlib
import os
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import sim36env  # noqa: E402

failures = []
VOLID = "IBMIRD"   # the volume the monitor's create command labels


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

        def settle():
            idle(30)
            session.settle(0.5, 5)
            return session.screen.text()

        def wait_end(timeout=300):
            # Judge the screen only once the guest has asked for input again
            # after the AID: until then the old screen, still showing "Ready
            # for option number or command", is on the client, and `wait
            # idle` can answer before the Enter even reaches the guest (or
            # while the job waits on diskette I/O).  On a loaded machine
            # that read the old screen as the command's end.
            deadline = time.time() + timeout
            while time.time() < deadline:
                if not session.invited.wait(min(5.0, max(0.0, deadline - time.time()))):
                    if proc.poll() is not None:
                        break
                    continue
                screen = settle()
                message = message_of(screen)
                if message is not None:
                    return message, screen
                if "Ready for option number or command" in screen and "procedure is running" not in screen:
                    return None, screen
                if proc.poll() is not None:
                    break
            return "TIMEOUT", session.screen.text()

        def run(line):
            session.type_at(22, 3, line)
            session.press("Enter")
            return wait_end()

        def answer(option):
            session._type(session.screen.input_fields()[0], option)
            session.press("Enter")
            return wait_end()

        out = monitor("create diskette0 %s 8 1024 --yes" % sim36env.monitor_path(floppy))
        out += monitor("diskette")
        check("the monitor made a writable diskette", "(read-only" not in out and "diskette drive:" in out, out)
        message, screen = run("FROMLIBR SAV,PROC,SAVPRC,I1,1,%s,#BUSYBUG" % VOLID)
        check("FROMLIBR to the writable diskette ends without a message", message is None, screen)
        check("FROMLIBR wrote SAVPRC", "SAVPRC" in label_names(floppy), repr(label_names(floppy)))

        # The tab is set while the diskette is out of the drive.
        monitor("diskette eject")
        monitor("set diskette0 readonly")
        out = monitor("diskette insert %s" % sim36env.monitor_path(floppy))
        out += monitor("diskette")
        check("the diskette is attached read-only, shown as write-protected",
              "write-protected diskette" in out, out)
        before = digest(floppy)
        mark = len(transcript)

        message, screen = run("SAVE EDITPROF,1,,%s" % VOLID)
        check("SAVE to the protected diskette: SYS-1468, options 1 2 3",
              message == "SYS-1468" and "write protected diskette" in screen and "Options ( 123 )" in screen, screen)
        message, screen = answer("3")
        check("option 3 cancels the SAVE", message is None, screen)

        message, screen = run("DELETE SAVPRC,I1")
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

        message, screen = run("TOLIBR SAVPRC,I1,,REPLACE,#BUSYBUG")
        check("TOLIBR reads the protected diskette without a message", message is None, screen)

        check("the protected image is unchanged", digest(floppy) == before)
        out = monitor("diskette")
        check("the drive answered the writes 45", "write request(s) answered 45, nothing written" in out, out)
        check("no request was refused", "REFUSED" not in "".join(transcript[mark:]), tail(transcript))

        # The operator's way out: make the diskette writable and retry.
        message, screen = run("SAVE EDITPROF,1,,%s" % VOLID)
        check("SAVE again: SYS-1468", message == "SYS-1468", screen)
        monitor("diskette eject")
        monitor("attach diskette0 %s rw" % sim36env.monitor_path(floppy))
        message, screen = answer("1")
        check("option 1 retries the SAVE on the now writable diskette", message is None, screen)
        check("the SAVE wrote EDITPROF", "EDITPROF" in label_names(floppy), repr(label_names(floppy)))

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
