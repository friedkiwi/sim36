#!/usr/bin/env python3
"""The `create` monitor command, end to end through the sim36 executable.

    create-media.py            no licensed media: sizes, attach, save config,
                               and the confirmation in a command file, on a
                               pipe and (POSIX) at an interactive terminal
    create-media.py --volume   with SIM36_VOLUME: IPL that volume with a
                               created diskette in the drive and let SSP's
                               INIT rename it

Nothing here binds a port except --volume, which uses the default
multiplexer and the station endpoints like the other 5250 gates.
"""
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


def check(name, condition, detail=""):
    print("  %s %s" % (name, "PASS" if condition else "FAIL"))
    if not condition:
        failures.append(name)
        if detail:
            print(detail)


def run_script(directory, lines, stdin_text=None):
    """Run monitor lines as a startup file (no listeners), then stdin."""
    config = os.path.join(directory, "start.sim")
    with open(config, "w") as f:
        f.write("set terminal multiplex off\n")
        for line in lines:
            f.write(line + "\n")
    proc = subprocess.run([sim36env.exe(), "-c", config], input=stdin_text if stdin_text is not None else "quit\n",
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, timeout=60)
    return proc.stdout


def m(path):
    return sim36env.monitor_path(path)


def self_contained():
    with tempfile.TemporaryDirectory(prefix="sim36-create-") as tmp:
        disk = os.path.join(tmp, "ssp51.img")
        floppy = os.path.join(tmp, "floppy.img")
        saved = os.path.join(tmp, "saved.sim")

        out = run_script(tmp, ["create disk0 %s 200M" % m(disk),
                               "create diskette0 %s 5.25" % m(floppy),
                               "show config",
                               "save config %s" % m(saved)])
        check("200M is the 209715200-byte disk the install guide used",
              os.path.getsize(disk) == 209715200, out)
        check("create reports the geometry",
              "819200 sectors of 256 bytes, 81920 blocks" in out, out)
        check("the created disk is attached", "volume ssp51.img: 819200 sectors" in out and
              "disk0                  %s  writable" % m(disk) in out, out)
        with open(disk, "rb") as f:
            f.seek(209715200 - 4096)
            check("the disk is blank", f.read() == bytes(4096))
        check("a 5.25-inch diskette is 1258496 bytes", os.path.getsize(floppy) == 1258496, out)
        with open(floppy, "rb") as f:
            image = f.read(26 * 256)
        check("the diskette carries VOL1 in label sector 7",
              image[6 * 256:6 * 256 + 10] == "VOL1IBMIRD".encode("cp037"))
        check("the created diskette is attached", "diskette0              %s  writable" % m(floppy) in out, out)
        with open(saved) as f:
            replay = f.read()
        lines = replay.splitlines()
        # The renderer quotes paths its own way (backslashes on Windows).
        check("save config writes attach lines, not create",
              any(line.startswith("attach disk0 ") and "ssp51.img" in line for line in lines) and
              any(line.startswith("attach diskette0 ") and "floppy.img" in line for line in lines) and
              not any(line.startswith("create ") for line in lines), replay)

        # An existing file in a command file: refused, nothing touched.
        out = run_script(tmp, ["create disk0 %s 20M" % m(disk)])
        check("a command file is refused without --yes",
              "exists and will be overwritten" in out and "--yes" in out, out)
        check("the refused file is untouched", os.path.getsize(disk) == 209715200)

        # The same on a pipe: the next line is never taken as the answer.
        out = run_script(tmp, ["attach diskette0 %s" % m(floppy)],
                         "create diskette0 %s 8\ny\nshow config\nquit\n" % m(floppy))
        check("piped input is refused without --yes",
              "diskette0 holds" in out and "--yes" in out and "unknown command 'y'" in out, out)
        check("the refused diskette is untouched", os.path.getsize(floppy) == 1258496)

        out = run_script(tmp, ["attach disk0 %s" % m(disk), "create disk0 %s 30M --yes" % m(disk), "show config"])
        check("--yes replaces the file and reattaches it",
              os.path.getsize(disk) == 30 * 1048576 and "volume ssp51.img: 122880 sectors" in out, out)

        out = run_script(tmp, ["create disk0 %s 64M" % m(os.path.join(tmp, "odd.img"))])
        check("a size SSP refuses is refused with its neighbours", "60M and 65M" in out and
              not os.path.exists(os.path.join(tmp, "odd.img")), out)

        if os.name == "posix":
            interactive(tmp, disk)


def interactive(tmp, disk):
    """At a terminal the operator is asked; no leaves the file, yes replaces it."""
    import pty
    import select

    config = os.path.join(tmp, "tty.sim")
    with open(config, "w") as f:
        f.write("set terminal multiplex off\nattach disk0 %s\n" % m(disk))
    pid, fd = pty.fork()
    if pid == 0:
        # Keep the line editor's history out of the operator's own.
        os.environ["XDG_STATE_HOME"] = tmp
        os.execv(sim36env.exe(), [sim36env.exe(), "-c", config])
    transcript = b""

    def until(text, timeout=20):
        """Wait for `text` in output not yet consumed; consume through it."""
        nonlocal transcript, seen
        deadline = time.time() + timeout
        while text.encode() not in transcript[seen:]:
            left = deadline - time.time()
            if left <= 0:
                return False
            ready, _, _ = select.select([fd], [], [], left)
            if ready:
                try:
                    transcript += os.read(fd, 4096)
                except OSError:
                    return False
        seen = transcript.index(text.encode(), seen) + len(text)
        return True

    seen = 0
    try:
        ok = until("sim36> ")
        os.write(fd, ("create disk0 %s 20M\r" % m(disk)).encode())
        ok = ok and until("Continue? [y/N] ")
        os.write(fd, b"n\r")
        ok = ok and until("create cancelled") and until("sim36> ")
        check("the terminal asks and a no cancels", ok and os.path.getsize(disk) == 30 * 1048576,
              transcript.decode(errors="replace"))
        mark = len(transcript)
        os.write(fd, ("create disk0 %s 20M\r" % m(disk)).encode())
        ok = until("Continue? [y/N] ")
        os.write(fd, b"y\r")
        ok = ok and until("volume ssp51.img: 81920 sectors") and until("sim36> ")
        check("a yes replaces and attaches", ok and os.path.getsize(disk) == 20 * 1048576,
              transcript[mark:].decode(errors="replace"))
        os.write(fd, b"quit\r")
        until("never", timeout=2)
    finally:
        try:
            os.kill(pid, 9)
        except OSError:
            pass
        os.waitpid(pid, 0)
        os.close(fd)


def volume():
    from tn5250drive import Session

    with tempfile.TemporaryDirectory(prefix="sim36-create-volume-") as tmp:
        floppy = os.path.join(tmp, "blank.img")
        template = os.path.join(tmp, "machine.sim.in")
        with open(os.path.join(HERE, "default-machine.sim.in")) as f:
            text = f.read()
        with open(template, "w") as f:
            f.write(text + "create diskette0 %s 8\n" % m(floppy))
        config = sim36env.default_config(template, attach_mode="overlay")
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

        def label():
            with open(floppy, "rb") as f:
                return f.read(26 * 128)[6 * 128:6 * 128 + 80].decode("cp037")

        sessions = []
        try:
            wait_monitor("blank initialized diskette", timeout=30)
            check("the configuration file created the diskette", label().startswith("VOL1IBMIRD"))
            command("set machine ipl-type unattend")
            mark = len(transcript)
            command("ipl")
            command("wait idle 90")
            wait_monitor("wait: guest is idle after", after=mark)
            # W1 first: on an unattended IPL its connection completes
            # workstation initialization.
            for station, user in ((0, "YVANJ"), (1, "YVANJ2")):
                session = Session(2300, name="W%d" % (station + 1)).connect(timeout=25)
                sessions.append(session)
                session.wait_for_text("Connect to workstation", timeout=20)
                session.type_into("Connect to workstation", "0.%d" % station)
                session.press("Enter")
                session.wait_for_text("SIGN ON", timeout=60)
                session.type_into("User ID", user)
                session.fill_ipl_date_time()
                mark = len(transcript)
                command("wait idle 30")
                wait_monitor("wait: guest is idle after", timeout=35, after=mark)
                session.press("Enter")
                session.wait_for_main(timeout=90)
            session = sessions[1]
            mark = len(transcript)
            command("wait idle 30")
            wait_monitor("wait: guest is idle after", timeout=35, after=mark)
            session.type_at(22, 3, "INIT NEWVOL,SIM36GATE,RENAME")
            session.press("Enter")
            deadline = time.time() + 120
            renamed = False
            while time.time() < deadline and not renamed:
                mark = len(transcript)
                command("wait idle 5")
                wait_monitor("wait: guest is idle after", timeout=35, after=mark)
                renamed = label().startswith("VOL1NEWVOL")
            vol1 = label()
            check("SSP's INIT renames the created diskette",
                  renamed and vol1[37:46] == "SIM36GATE", repr(vol1) + "\n" + "".join(transcript[-40:]))
            text = "".join(transcript)
            check("no processor check", "CHECK [" not in text, "".join(transcript[-60:]))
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


def main():
    if "--volume" in sys.argv[1:]:
        sim36env.volume()   # exits 77 without SIM36_VOLUME
        volume()
    else:
        self_contained()
    print("%d failed" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
