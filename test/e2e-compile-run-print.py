#!/usr/bin/env python3
"""Enter a program through the guest, compile it, run it, read what it printed.

    e2e-compile-run-print.py rpg     an RPG II report program (r5, r5.1, r4, r3)
    e2e-compile-run-print.py basic   a BASIC program (r5.1: the only release
                                     bitsavers has BASIC for)

RPG: the console signs on; BLDLIBR makes a library; SEU enters a report
program of our own (an F specification for a PRINTER file, a heading line
on 1P, a calculation 6 * 7 and a total line on LR); RPGC compiles it, which
prints the compile listing; OCL loads and runs it.  The printer the
release's configuration names (1.0 on the r5 fixture, 0.1 elsewhere) is a
`txtout` printer, so each spool file lands as one text file: the report
must hold the heading and "ANSWER IS 42", the product the program computed,
and end with its form feed; the listing must name the program.

BASIC: BASIC's session takes two numbered statements, PRINT #255 (the
system printer, file reference 255) and END; RUN runs them, OFF leaves; the
printed line must be the text and 42.

Nothing pinned to a volume's bytes: the checks read the guest's own output.
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import e2e_machine as e2e  # noqa: E402

LIBRARY = "E2ELIB"
MEMBER = "RPTST"


def spec(*columns):
    """One 80-column specification from (column, text) pairs, 1-based."""
    line = [" "] * 80
    for col, text in columns:
        for i, ch in enumerate(text):
            line[col - 1 + i] = ch
    return "".join(line).rstrip()


# The report program: RPG II specification columns (H 75-80 program name, of which SEU's line takes 75-79;
# F 7 name, 15 type, 19 format, 24-27 record length, 40-46 device; C 18
# factor 1, 28 operation, 33 factor 2, 43 result, 49-51 length, 52
# decimals, 54 resulting indicator; O 15 type, 18 space after, 19-20 skip
# before, 24 indicator, 32 field, 38 edit code, 40-43 end position, 45
# constant).
RPG = [
    spec((6, "H"), (75, MEMBER)),
    spec((6, "F"), (7, "REPORT"), (15, "O"), (19, "F"), (20, " 132"), (24, " 132"), (40, "PRINTER")),
    spec((6, "C"), (18, "6"), (28, "MULT"), (33, "7"), (43, "ANSWER"), (49, "  3"), (52, "0")),
    spec((6, "C"), (28, "SETON"), (54, "LR")),
    spec((6, "O"), (7, "REPORT"), (15, "H"), (18, "2"), (19, "01"), (24, "1P")),
    spec((6, "O"), (40, "  30"), (45, "'SIM36 E2E RPG REPORT'")),
    spec((6, "O"), (7, "REPORT"), (15, "T"), (18, "1"), (24, "LR")),
    spec((6, "O"), (40, "  19"), (45, "'ANSWER IS'")),
    spec((6, "O"), (32, "ANSWER"), (38, "Z"), (40, "  23")),
]

BASIC = [
    '10 PRINT #255: "SIM36 E2E BASIC";6*7',
    "20 END",
]


def type_at_cursor(s, text):
    with s.lock:
        field = s.screen.field_at(*s.screen.cursor)
        if field is None:
            raise LookupError("%s: no input field under the cursor. Screen was:\n%s" % (s.name, s.screen.text()))
        s._type(field, text)


def seu_member(m, member, kind, lines):
    s = m.session
    e2e.enter_command(s, "SEU %s,%s,,,%s" % (member, kind, LIBRARY))
    s.wait_for_text("Enter or update statement number", timeout=300)
    for n, line in enumerate(lines, 2):
        s.wait_for_invite(60)
        type_at_cursor(s, line)
        s.press("Enter")
        s.wait_for_text("%04d.00" % n, timeout=60)
    s.wait_for_invite(60)
    s.press("F7")
    s.wait_for_text("END OF JOB OPTION MENU", timeout=60)
    s.type_into("Specify the option you want", "1")
    s.press("Enter")
    s.wait_for_text("Library member subtype", timeout=60)
    s.press("Enter")
    e2e.wait_ready(s, 120)


def wait_for_job(m, pattern, timeout=180):
    """The first completed printer job with a line matching `pattern`."""
    deadline = time.monotonic() + timeout
    while True:
        for name, text in m.printed_jobs():
            if e2e.lines_matching(text, pattern):
                return name, text
        if time.monotonic() >= deadline:
            return None
        time.sleep(0.5)


def rpg(m, check):
    s = m.session
    e2e.run_command(m, "BLDLIBR %s,20" % LIBRARY, 120)
    seu_member(m, MEMBER, "R", RPG)
    check("SEU saved the RPG II member", True)
    # A clean compile returns to the command display; diagnostics would
    # leave RPGC's message waiting instead.
    e2e.run_command(m, "RPGC %s,%s" % (MEMBER, LIBRARY))
    with s.lock:
        clean = not s.screen.contains("RPG-")
    check("RPGC compiled it without a message", clean, s.screen.text() if not clean else "")
    e2e.enter_command(s, "// LOAD %s,%s" % (MEMBER, LIBRARY))
    m.idle(60)
    e2e.run_command(m, "// RUN")
    m.end_print_job()
    # The listing and the report are two spool files, two printer jobs.
    job = wait_for_job(m, r"^\s*ANSWER IS\s+\d+\s*$", timeout=180)
    listing = wait_for_job(m, r"SOURCE PROGRAM NAME-+ %s\b" % MEMBER, timeout=60)
    check("RPGC's compile listing was printed", listing is not None)
    check("the report was printed", job is not None)
    if job is None:
        return
    name, text = job
    heading = e2e.lines_matching(text, r"^\s{10}SIM36 E2E RPG REPORT\s*$")
    answer = e2e.lines_matching(text, r"^\s{10}ANSWER IS\s+42\s*$")
    check("heading line at column 11 (end position 30)", len(heading) == 1, repr(text[:400]))
    check("total line: ANSWER IS 42, the product 6 * 7", len(answer) == 1, repr(text[:400]))
    check("the heading prints before the total", bool(heading and answer) and
          text.index(heading[0]) < text.index(answer[0]))
    check("the report ends with a form feed", text.rstrip("\n").endswith("\f"), repr(text[-40:]))
    check("the listing and the report are separate spool files", listing is not None and listing[0] != name)


def basic(m, check):
    s = m.session
    e2e.enter_command(s, "BASIC")
    s.wait_for_text("BAS-0001", timeout=300)
    for line in BASIC:
        e2e.enter_command(s, line)
        time.sleep(0.2)
    e2e.enter_command(s, "RUN")
    m.idle(60)
    e2e.enter_command(s, "OFF")
    e2e.wait_ready(s, 120)
    m.end_print_job()
    job = wait_for_job(m, r"^SIM36 E2E BASIC", timeout=180)
    check("the BASIC program's output was printed", job is not None)
    if job is None:
        return
    text = job[1]
    printed = e2e.lines_matching(text, r"^SIM36 E2E BASIC\s+42\s*$")
    check("the printed line is the text and 6*7 = 42", len(printed) == 1, repr(text[:400]))
    check("the job ends with a form feed", text.rstrip("\n").endswith("\f"), repr(text[-40:]))


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else "rpg"
    volume, release = e2e.gate_volume()
    print("volume: %s, printer at %s, %s" % (release, e2e.printer_station(release), mode))
    check = e2e.Checks()
    m = e2e.Machine(volume, release)
    try:
        m.ipl()
        m.sign_on()
        check("the console signed on", True)
        (basic if mode == "basic" else rpg)(m, check)
    except Exception as e:  # noqa: BLE001 - reported, the gate fails
        check("no step failed", False, str(e))
        if m.session is not None:
            print(m.session.screen.render("=== W1 ==="))
        print(m.monitor_tail(30, lambda line: not line.startswith(("console: ", "printer "))))
    finally:
        jobs = m.printed_jobs()
        print("printer jobs: %s" % (", ".join(name for name, _ in jobs) or "none"))
        keep = os.environ.get("S36_E2E_KEEP")
        if keep:
            for name, text in jobs:
                with open(os.path.join(keep, name), "w") as f:
                    f.write(text)
        m.quit()
    return check.summary()


if __name__ == "__main__":
    sys.exit(main())
