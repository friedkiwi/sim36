#!/usr/bin/env python3
"""`panic` while the guest compiles: the dump is complete and SIM/36 leaves.

The console signs on to the r5 volume, SEU enters the report program of
e2e-compile-run-print.py and a procedure that compiles it again and again:
one compilation is over before an operator could type.  While W1 shows
"RPGC procedure is running" the operator types `panic` and answers its two
questions.  RUNNING.md section 6 documents what follows: the machine is
frozen, an owner-only ZIP is written with the configuration replay, trace
settings, station state, main storage, the runtime and control-processor
state and the last I/O buffers, its name is printed, and SIM/36 leaves.
Checked:

  - SIM/36 prints the dump's name and exits by itself, with status 0;
  - the ZIP reads back (every member's CRC) and holds every section, with no
    capture errors and no media (no disk, diskette, tape or overlay images);
  - the dump shows the instant of the panic: the console's screen is RPGC's
    running display, more than one task is on the task queue, and main
    storage is the machine's backing store (whole 2 KiB pages, never less
    than 256 KiB);
  - the operator's two answers are kept verbatim.
"""
import os
import re
import sys
import time
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import e2e_machine as e2e  # noqa: E402
import importlib.util  # noqa: E402

_spec = importlib.util.spec_from_file_location("e2e_compile", os.path.join(HERE, "e2e-compile-run-print.py"))
compile_gate = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(compile_gate)

WHAT = "panic taken while RPGC compiles RPTST"
HOW = "e2e_panic_under_load: sign on, SEU, RPGC, panic"
LOAD = "RPTLOAD"
RUNNING = "RPGC procedure is running"
COMPILATIONS = 40
REQUIRED = [
    "README.txt", "operator/what-happened.txt", "operator/how-to-reproduce.txt", "config/config.sim",
    "config/summary.txt", "trace/settings.txt", "stations/chassis-listeners.txt",
    "runtime/main-storage.bin", "runtime/runtime.bin", "runtime/summary.txt", "runtime/check-history.txt",
    "runtime/tasks.txt", "runtime/csp-state.txt", "runtime/system-queue-space.txt", "runtime/device-state.txt",
    "runtime/scheduler.txt", "io/fixed-disk-last-read.bin", "io/diskette-last-read.bin", "io/tape-last-read.bin",
    "stations/0_0/state.txt", "stations/0_0/device-screen.txt", "stations/0_0/console-screen-ebcdic.bin",
    "trace/deferred-tail.txt",
]


def main():
    volume, release = e2e.gate_volume()
    print("volume: %s" % release)
    check = e2e.Checks()
    m = e2e.Machine(volume, release)
    dump = None
    try:
        m.ipl()
        s = m.sign_on()
        e2e.run_command(m, "BLDLIBR %s,20" % compile_gate.LIBRARY, 120)
        compile_gate.seu_member(m, compile_gate.MEMBER, "R", compile_gate.RPG)
        compile_gate.seu_member(m, LOAD, "P", ["RPGC %s,%s" % (compile_gate.MEMBER, compile_gate.LIBRARY)] *
                                COMPILATIONS)
        e2e.enter_command(s, "%s,%s" % (LOAD, compile_gate.LIBRARY))
        s.wait_for_text(RUNNING, timeout=120)
        mark = m.mark()
        m.command("panic")
        m.command(WHAT)
        m.command(HOW)
        line = m.wait_monitor("panic dump created: ", timeout=120, after=mark)
        dump = line.split("panic dump created: ", 1)[1].strip()
        check("SIM/36 names the dump", os.path.isfile(dump), dump)
        try:
            status = m.proc.wait(timeout=60)
        except Exception:  # noqa: BLE001 - it did not leave
            status = None
        check("SIM/36 leaves by itself after the dump (status 0)", status == 0, "status %r" % status)
        if not os.path.isfile(dump):
            return check.summary()
        if os.name == "posix":
            check("the dump is owner-only (0600)", (os.stat(dump).st_mode & 0o777) == 0o600)
        with zipfile.ZipFile(dump) as z:
            check("every member reads back (CRC)", z.testzip() is None)
            names = set(z.namelist())
            missing = [n for n in REQUIRED if n not in names]
            check("every section is there", not missing, ", ".join(missing))
            check("no capture errors", "capture-errors.txt" not in names,
                  z.read("capture-errors.txt").decode(errors="replace") if "capture-errors.txt" in names else "")
            media = [n for n in names if re.search(r"(^|/)(media|overlay)(/|$)|disk[0-9]+\.img$|diskette[0-9]+\.img$", n)]
            check("no media in the dump", not media, ", ".join(media))
            check("the operator's answers are kept",
                  z.read("operator/what-happened.txt").decode() == WHAT and
                  z.read("operator/how-to-reproduce.txt").decode() == HOW)
            screen = z.read("stations/0_0/device-screen.txt").decode(errors="replace")
            check("W1 shows RPGC running at the instant of the panic", RUNNING in screen)
            tasks = z.read("runtime/tasks.txt").decode(errors="replace")
            found = re.search(r"(\d+) valid tasks captured", tasks)
            check("the task queue holds the compile and the system's tasks", bool(found) and int(found.group(1)) > 1,
                  found.group(0) if found else "no task count")
            storage = z.getinfo("runtime/main-storage.bin").file_size
            check("main storage is captured (%d KiB)" % (storage // 1024), storage >= 256 * 1024 and storage % 2048 == 0)
            config = z.read("config/config.sim").decode(errors="replace")
            check("the configuration replay names the overlay volume", "overlay" in config and "attach disk0" in config)
            check("the printer's state is there", any(n.startswith("printers/") and n.endswith("/state.txt")
                                                      for n in names))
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
