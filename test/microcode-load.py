#!/usr/bin/env python3
"""Generate SSP releases on System/36 system unit models and load the
functional microcode: docs/microcode.md, end to end.

SIM36_RELEASE_MEDIA names a directory holding the bitsavers files the
releases come in: S36_R01.zip .. S36_R04.zip, S36_1013.IMD,
S36_MCODE_DISKT24.IMD and S36-5.25.zip (the files `autoinstall` downloads).
Without it the gate is skipped.  Nothing from the media is stored in the
repository: the diskettes are converted, and each volume generated, in a
temporary directory.

For every run: create a blank 200 MB disk, select the machine model, IPL
attended from the release's first volume, answer "Load functional
microcode?", insert each volume SSP asks for (the microcode volume
included), press Enter on every message, and wait for the end of
generation.  Then IPL from the generated disk and wait for the IPL sign-on.

The checks: no SYS-3913 (unresolved microcode reference) on any panel; with
Y the microcode volume is requested, with N it is not; the generation ends
(SSP's final panel or its own stop); and the generated disk IPLs to IPL
SIGN ON.

    microcode-load.py                  the gate set (r3 r4 51, Y)
    microcode-load.py r1:Y r2:Y 51:N   chosen runs, release:answer

Options for investigation (the gate uses none of them):
    --verbose         print each new screen as it appears
    --trace           turn on `trace csp,disk` (large logs)
    --monitor=CMD     send a monitor command before the IPL (repeatable)
    --paused=CMD      IPL paused, send CMD (repeatable), then start
    --keep=DIR        keep each run's monitor transcript in DIR
    --model=MODEL     generate on another machine model
    --disk-mb=N       generate on an N MB disk instead of 200 MB (30 gives a
                      5362 its 30 MB drive's unit definition records)
    --disk-bytes=N    generate on an N-byte disk (67558400 gives a 5364 its
                      Solar II drive's disk record)
    --force-bypass    send the answer even when SSP shows the prompt as a
                      non-display bypass field, which a real display cannot
                      type into (Release 1 to 4 on a blank disk)

S36_PORT_BASE moves the multiplexer (default 2300; run n listens on base + n).
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import sim36env  # noqa: E402
from tn5250drive import Session  # noqa: E402

DISK_BYTES = 209715200
for _a in sys.argv[1:]:
    if _a.startswith("--disk-mb="):
        DISK_BYTES = int(_a.split("=", 1)[1]) * 1024 * 1024
    elif _a.startswith("--disk-bytes="):
        DISK_BYTES = int(_a.split("=", 1)[1])
VERBOSE = "--verbose" in sys.argv
FORCE_BYPASS = "--force-bypass" in sys.argv

# Each release: the model it is generated on, the volumes (request key ->
# (archive, member) or (image, None)) and the IPL volume.
RELEASES = {
    "r1": dict(model="5360", ipl="1", volumes={
        "1": ("S36_R01.zip", "S36_R01/S36_063.IMD"), "2": ("S36_R01.zip", "S36_R01/S36_064.IMD"),
        "6": ("S36_R01.zip", "S36_R01/S36_068.IMD"), "7": ("S36_R01.zip", "S36_R01/S36_069.IMD"),
        "DIAG24": ("S36_R01.zip", "S36_R01/S36_061.IMD")}),
    "r2": dict(model="5362", ipl="1", volumes={
        "1": ("S36_R02.zip", "S36_R02/S36_077.IMD"), "2": ("S36_R02.zip", "S36_R02/S36_078.IMD"),
        "7": ("S36_R02.zip", "S36_R02/S36_083.IMD"), "8": ("S36_R02.zip", "S36_R02/S36_084.IMD"),
        "DSKT02": ("S36_1013.IMD", None)}),
    "r3": dict(model="5360", ipl="01", volumes={
        "01": ("S36_R03.zip", "S36_R03/S36_031.IMD"), "02": ("S36_R03.zip", "S36_R03/S36_032.IMD"),
        "03": ("S36_R03.zip", "S36_R03/S36_033.IMD"), "09": ("S36_R03.zip", "S36_R03/S36_039.IMD"),
        "10": ("S36_R03.zip", "S36_R03/S36_040.IMD"), "11": ("S36_R03.zip", "S36_R03/S36_041.IMD"),
        "DSKT24": ("S36_MCODE_DISKT24.IMD", None)}),
    "r4": dict(model="5362", ipl="01", volumes={
        "01": ("S36_R04.zip", "S36_R04/S36_109.IMD"), "02": ("S36_R04.zip", "S36_R04/S36_110.IMD"),
        "03": ("S36_R04.zip", "S36_R04/S36_111.IMD"), "07": ("S36_R04.zip", "S36_R04/S36_115.IMD"),
        "08": ("S36_R04.zip", "S36_R04/S36_116.IMD"), "09": ("S36_R04.zip", "S36_R04/S36_117.IMD"),
        "DSKT02": ("S36_R04.zip", "S36_R04/S36_095.IMD")}),
    "51": dict(model="5364", ipl="01", volumes={
        "01": ("S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-01.IMD"),
        "02": ("S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-02.IMD"),
        "05": ("S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-05.IMD"),
        "06": ("S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-06.IMD"),
        "07": ("S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-07.IMD"),
        "DSKT12": ("S36-5.25.zip", "S36-5.25/MCODE12.IMD")}),
}
GATE_RUNS = ["r3:Y", "r4:Y", "51:Y"]


def visible_rows(screen):
    """The screen as a 5250 display shows it: text after a non-display
    attribute is blank until the next attribute."""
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
    return "\n".join(rows)


def media_root():
    root = os.environ.get("SIM36_RELEASE_MEDIA", "")
    if not root or not os.path.isdir(root):
        print("SKIP: set SIM36_RELEASE_MEDIA to the directory holding the release media")
        sys.exit(77)
    if not os.path.exists(sim36env.exe()):
        print("SKIP: no sim36 executable at %s (set SIM36)" % sim36env.exe())
        sys.exit(77)
    return root


def prepare(root, release, work):
    """Convert the release's volumes to flat images; key -> image path."""
    spec = RELEASES[release]
    imd = os.path.join(work, "imd")
    flat = os.path.join(work, "flat")
    os.makedirs(imd, exist_ok=True)
    images = {}
    for key, (archive, member) in spec["volumes"].items():
        src = os.path.join(root, archive)
        if member is None:
            path = src
        else:
            path = os.path.join(imd, key + ".IMD")
            with zipfile.ZipFile(src) as z, z.open(member) as f, open(path, "wb") as out:
                shutil.copyfileobj(f, out)
        if not os.path.isfile(path):
            raise FileNotFoundError(path)
        converted = os.path.join(imd, "%s.IMD" % key)
        if path != converted:
            shutil.copyfile(path, converted)
        images[key] = converted
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "imd2flat.py"), "--allow-bad", "-o", flat] + list(images.values()),
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    # SSP numbers the set "02 of 11" on some releases and "2 of 7" on others.
    return {(str(int(k)) if k.isdigit() else k): sim36env.monitor_path(os.path.join(flat, k + ".img"))
            for k in images}


class Machine:
    def __init__(self, work, port):
        self.work = work
        config = os.path.join(work, "machine.sim")
        with open(config, "w") as f:
            f.write("set terminal multiplex listen 127.0.0.1:%d\n" % port)
            f.write("set station 0.0 role console\n")
            f.write("set station 0.1 role printer\n")
        self.emu = subprocess.Popen([sim36env.exe(), "-c", config], cwd=ROOT, stdin=subprocess.PIPE,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1,
                                    errors="replace")
        self.transcript = []
        self.lock = threading.Condition()
        threading.Thread(target=self._collect, daemon=True).start()
        self.port = port
        self.w1 = None

    def _collect(self):
        for line in iter(self.emu.stdout.readline, ""):
            with self.lock:
                self.transcript.append(line)

    def command(self, line):
        self.emu.stdin.write(line + "\n")
        self.emu.stdin.flush()

    def text(self, after=0):
        with self.lock:
            return "".join(self.transcript[after:])

    def mark(self):
        with self.lock:
            return len(self.transcript)

    def checked(self, after):
        t = self.text(after)
        return "SRC posted: CHECK" in t or "machine check" in t or "error stop" in t

    def stopped(self):
        at = self.mark()
        self.command("show status")
        for _ in range(40):
            t = self.text(at)
            if "machine " in t:
                return "machine stopped" in t
            time.sleep(0.25)
        return False

    def connect(self):
        self.w1 = Session(self.port, name="W1", device_name="0.0")
        self.w1.connect(timeout=30)

    def close(self):
        if self.w1 is not None:
            self.w1.close()
        try:
            self.command("stop")
            self.command("quit")
            self.emu.wait(timeout=20)
        except Exception:  # noqa: BLE001
            self.emu.kill()
            self.emu.wait(timeout=20)


def answer_after(w1, prompt, value, timeout=60):
    """Type into the first input field after the prompt text, which may be
    in a non-display field (the R1-R4 sign-on panel hides its prompts)."""
    deadline = time.time() + timeout
    while True:
        with w1.lock:
            where = None
            for row in range(1, 25):
                col = w1.screen.row_text(row).upper().find(prompt.upper())
                if col >= 0:
                    where = (row, col + 1 + len(prompt))
                    break
            pool = [f for f in w1.screen.fields if f.ffw is not None] if FORCE_BYPASS else w1.screen.input_fields()
            fields = [f for f in pool
                      if where and (f.row > where[0] or (f.row == where[0] and f.col >= where[1]))]
        if where:
            # The answer may already be the panel's default.
            rest = w1.screen.row_text(where[0])[where[1] - 1:].replace(".", " ").split()
            if rest and rest[-1] == value:
                return
        if fields:
            fields.sort(key=lambda f: (f.row, f.col))
            f = fields[0]
            if f.bypass:
                # EXPERIMENT ONLY (--force-bypass): a real display cannot
                # type into a bypass field; this client sends it anyway.
                with w1.lock:
                    f._pending = value.encode("cp037").ljust(f.length, b"\x40")
                    f.mdt = True
                return
            w1.type_at(f.row, f.col, value)
            return
        if time.time() > deadline:
            raise LookupError("no input field after %r:\n%s" % (prompt, w1.screen.render()))
        time.sleep(1)


REQUEST = re.compile(r"Insert diskette:\s+(\S+)\s+of\s+\S+")
LABEL = re.compile(r"(?:Label|Volume ID)\s*-\s*([A-Z0-9#@$][A-Z0-9#@$-]*)")
END_PANEL = "MSIPL from disk required"


def run(root, release, answer, keep=None, port=2300):
    """One generation and disk IPL; returns (failures, summary dict)."""
    spec = dict(RELEASES[release])
    for a in sys.argv[1:]:
        if a.startswith("--model="):
            spec["model"] = a.split("=", 1)[1]
    work = tempfile.mkdtemp(prefix="sim36-microcode-load-%s-" % release)
    failures = []
    summary = {"release": release, "model": spec["model"], "answer": answer}

    def check(name, ok, detail=""):
        print("  %s %s %s%s" % ("PASS" if ok else "FAIL", release + ":" + answer, name,
                                ("  (%s)" % detail[-1500:]) if detail and not ok else ""))
        if not ok:
            failures.append(name)
        return ok

    mach = None
    try:
        images = prepare(root, release, work)
        disk = os.path.join(work, "disk.img")
        with open(disk, "wb") as f:
            f.truncate(DISK_BYTES)
        mach = Machine(work, port)
        if "--trace" in sys.argv:
            mach.command("trace csp,disk")
        for a in sys.argv[1:]:
            if a.startswith("--monitor="):
                mach.command(a.split("=", 1)[1])
        mach.command("set machine model %s" % spec["model"])
        mach.command("set machine ipl-source diskette")
        mach.command("set machine ipl-type attend")
        mach.command("attach disk0 %s" % sim36env.monitor_path(disk))
        mach.command("attach diskette0 %s ro" % images[str(int(spec["ipl"]))])
        time.sleep(1)
        if mach.emu.poll() is not None:
            raise RuntimeError("sim36 exited at start-up:\n" + mach.text())
        mach.connect()
        start = mach.mark()
        paused = [a.split("=", 1)[1] for a in sys.argv[1:] if a.startswith("--paused=")]
        if paused:
            mach.command("ipl pause")
            time.sleep(1)
            for c in paused:
                mach.command(c)
            mach.command("start")
        else:
            mach.command("ipl")
        w1 = mach.w1

        def screen():
            return visible_rows(w1.screen)

        def wait(pred, what, timeout):
            deadline = time.time() + timeout
            while time.time() < deadline:
                if mach.emu.poll() is not None:
                    raise RuntimeError("sim36 exited waiting for %s" % what)
                if mach.checked(start):
                    raise RuntimeError("the machine stopped on a check waiting for %s:\n%s"
                                       % (what, mach.text(start)[-3000:]))
                s = screen()
                if pred(s):
                    w1.settle(quiet=1.0, timeout=30)
                    s = screen()
                    if pred(s):
                        return s
                time.sleep(0.5)
            raise TimeoutError("W1 did not show %s:\n%s" % (what, screen()))

        s = wait(lambda s: "SSP GENERATION AND RELOAD - SIGN ON" in s, "the generation sign-on", 300)
        answer_after(w1, "functional microcode", answer)
        w1.press("Enter", wait_invite=60)

        t_start = time.time()
        seen3913 = set()
        requested = []
        retries = {}
        repeats = 0
        texts = []
        last_volume = None
        ended = None
        quiet_since = None
        last_screen = None
        deadline = time.time() + 1800
        while time.time() < deadline:
            if mach.checked(start):
                raise RuntimeError("the machine stopped on a check:\n%s" % mach.text(start)[-3000:])
            s = screen()
            for line in s.splitlines():
                if "SYS-3913" in line:
                    seen3913.add(line.strip())
                if "Microcode load complete" in line and "Microcode load complete" not in texts:
                    texts.append("Microcode load complete")
            if s != last_screen:
                last_screen, quiet_since = s, time.time()
                if VERBOSE:
                    lines = [x.strip() for x in s.splitlines() if x.strip()]
                    print("    [%s %4ds] %s" % (release, int(time.time() - t_start), " | ".join(lines)[:400]),
                          flush=True)
            if END_PANEL in s and "SYS-3913" not in s:
                # SSP repaints this panel on every Enter until the operator
                # IPLs from disk: the generation is over.
                w1.settle(quiet=2.0, timeout=30)
                ended = "panel"
                break
            # A volume is named by its label (DSKT02, DIAG24) or, for the
            # SSP set, by its number; the first one this run has wins.
            number = REQUEST.search(s)
            names = LABEL.findall(s) + ([number.group(1)] if number else [])
            names = [str(int(n)) if n.isdigit() else n for n in names]
            wanted = next((n for n in names if n in images), names[0] if names else None)
            if not re.search(r"Insert (?:microcode )?diskette:", s) or "Processing input" in s:
                wanted = None
            if wanted and ("SYS-3904" in s or "SYS-3906" in s) and wanted == last_volume and wanted in images:
                # Wrong diskette: an operator takes it out and inserts the
                # requested one again.
                retries[wanted] = retries.get(wanted, 0) + 1
                if retries[wanted] > 3:
                    raise RuntimeError("SSP refuses volume %s:\n%s" % (wanted, s))
                last_volume = None
            if wanted and "INPUT/OUTPUT" in s and wanted != last_volume and wanted in images:
                w1.settle(quiet=1.0, timeout=30)
                requested.append(wanted)
                last_volume = wanted
                mach.command("attach diskette0 %s ro" % images[wanted])
                w1.press("Enter", wait_invite=60)
                continue
            if wanted and "INPUT/OUTPUT" in s and wanted not in images:
                raise RuntimeError("SSP asks for a volume this run does not have: %s\n%s" % (wanted, s))
            if ("MESSAGES" in s and "Press Enter to continue" in s and "IPL initialization in process" not in s
                    and time.time() - quiet_since > 2):
                try:
                    w1.press("Enter", wait_invite=60)
                except Exception:  # noqa: BLE001 - SSP may be ending the generation itself
                    pass
                quiet_since = time.time()
                continue
            if "INPUT/OUTPUT" in s and "Press Enter to continue" in s and time.time() - quiet_since > 20:
                # The panel has not moved since the diskette went in: an
                # operator presses Enter again.
                repeats += 1
                if repeats > 5:
                    raise RuntimeError("SSP does not move on from:\n%s" % s)
                try:
                    w1.press("Enter", wait_invite=10)
                except Exception:  # noqa: BLE001 - no invite yet; try again later
                    pass
                quiet_since = time.time()
                continue
            if time.time() - quiet_since > 30 and mach.stopped():
                ended = "stopped"
                break
            time.sleep(1)
        summary["requested"] = requested
        summary["sys3913"] = len(seen3913)
        summary["ended"] = ended
        check("generation ends", ended is not None, screen())
        check("no SYS-3913", not seen3913, "\n".join(sorted(seen3913)))
        microcode = [v for v in requested if not v.isdigit()]
        if answer == "Y":
            check("the microcode volume is requested", bool(microcode), repr(requested))
        else:
            check("no microcode volume is requested", not microcode, repr(requested))
        gen = mach.text(start)
        summary["word41"] = "load-module directory's sector" in gen
        summary["refused"] = len(re.findall(r"not implemented|refus", gen))

        # IPL the generated disk.
        mach.command("eject diskette0")
        mach.command("reset --yes")
        mach.command("set machine ipl-source disk")
        start = mach.mark()
        mach.command("ipl")
        s = wait(lambda s: "IPL SIGN ON" in s, "the IPL sign-on", 600)
        summary["ipl"] = check("IPL from the generated disk reaches IPL SIGN ON", "IPL SIGN ON" in s, s)
        if keep:
            with open(os.path.join(keep, "%s-%s.log" % (release, answer)), "w") as f:
                f.write(mach.text())
    except Exception as e:  # noqa: BLE001 - a gate reports, it does not trace back
        print("  FAIL %s:%s %s" % (release, answer, e))
        failures.append("exception")
        if keep and mach is not None:
            with open(os.path.join(keep, "%s-%s.log" % (release, answer)), "w") as f:
                f.write(mach.text())
    finally:
        if mach is not None:
            mach.close()
        shutil.rmtree(work, ignore_errors=True)
    summary["failures"] = failures
    return failures, summary


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    keep = None
    for a in sys.argv[1:]:
        if a.startswith("--keep="):
            keep = a.split("=", 1)[1]
    root = media_root()
    runs = args or GATE_RUNS
    total = []
    total_runs = []
    for r in runs:
        release, _, answer = r.partition(":")
        answer = (answer or "Y").upper()
        if release not in RELEASES:
            print("unknown release %s" % release)
            return 2
        missing = [a for a, _ in RELEASES[release]["volumes"].values() if not os.path.isfile(os.path.join(root, a))]
        if missing:
            print("SKIP: SIM36_RELEASE_MEDIA has no %s" % ", ".join(sorted(set(missing))))
            return 77
        t0 = time.time()
        # Each run listens on its own port, so a client can never reach the
        # previous run's emulator while it shuts down.
        port = int(os.environ.get("S36_PORT_BASE", "2300")) + len(total_runs)
        total_runs.append(r)
        failures, summary = run(root, release, answer, keep, port)
        summary["seconds"] = int(time.time() - t0)
        print("RESULT %s" % summary)
        total += ["%s:%s %s" % (release, answer, f) for f in failures]
    if total:
        print("FAIL: %d check(s) failed: %s" % (len(total), "; ".join(total)))
        return 1
    print("PASS: every run generated without SYS-3913 and IPLed from disk")
    return 0


if __name__ == "__main__":
    sys.exit(main())
