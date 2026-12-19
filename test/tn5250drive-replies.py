#!/usr/bin/env python3
"""The input records test/tn5250drive.py builds for each 5250 read command.

No emulator and no volume: a synthetic data stream defines the fields, and the
driver's reply is compared with what a 5250 display sends (5494 Functions
Reference SC30-3533 15.10 and 15.11, lib5250 session.c):

  - Read Input Fields (04 42): cursor, AID, then every format-table field at
    full length in table order, no SBA orders, nulls as blanks; nothing after
    the AID while no field's MDT is on, or for an AID that carries no data.
  - Read MDT Fields (04 52): SBA, address and data for each field whose MDT
    is on, trailing nulls left off, other nulls as blanks.
  - Read MDT Alternate (04 82): the same, with the other nulls kept.
  - PF keys the SOH masks carry no data; a read's CC1 resets MDT flags after
    the read is answered.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tn5250drive as tn  # noqa: E402

failures = 0


def check(name, got, want):
    global failures
    if got == want:
        print("  %-58s PASS" % name)
    else:
        failures += 1
        print("  %-58s FAIL\n    got  %s\n    want %s" % (name, got.hex(" "), want.hex(" ")))


def e(text):
    return text.encode("cp037")


def panel(read, soh=b"", cc1=0x00, first_ffw=0x4000):
    """Clear Unit, a WTD with two input fields and one bypass field, then the
    read command.  Field 1 at row 5 col 11 (5 long), field 2 at row 6 col 11
    (4 long), a bypass field at row 7 col 11 (3 long) holding 'BYP'."""
    body = bytes([0x04, 0x40, 0x04, 0x11, 0x00, 0x00]) + soh
    body += bytes([0x11, 5, 10, 0x1D, first_ffw >> 8, first_ffw & 0xFF, 0x20, 0x00, 5])
    body += bytes([0x11, 6, 10, 0x1D, 0x40, 0x00, 0x20, 0x00, 4])
    body += bytes([0x11, 7, 10, 0x1D, 0x60, 0x00, 0x20, 0x00, 3]) + e("BYP")
    body += bytes([0x04, read, cc1, 0x00])
    s = tn.Session(0, name="replies")
    tn.Parser(s.screen, s.trace).apply(body)
    # Clear Unit leaves the model blank; a display's input fields start null.
    for f in s.screen.fields:
        if not f.bypass:
            for r, c in f.positions():
                s.screen.put(s.screen._off(r, c), 0x00)
    return s


def record(s, aid="Enter"):
    rec, _ = s.build_input_record(aid, cursor=(5, 11))
    return rec[10:]


print("Read Input Fields (04 42)")
s = panel(0x42)
s._type(s.screen.fields[0], "AB")
check("all fields, full length, no SBA, nulls as blanks", record(s),
      bytes([5, 11, 0xF1]) + e("AB   ") + e("    ") + e("BYP"))
s = panel(0x42)
check("no MDT on: cursor and AID only", record(s), bytes([5, 11, 0xF1]))
s = panel(0x42, first_ffw=0x4800)
check("an MDT set by the FFW sends every field", record(s),
      bytes([5, 11, 0xF1]) + e("     ") + e("    ") + e("BYP"))
s = panel(0x42)
s._type(s.screen.fields[0], "AB")
check("Help carries no field data", record(s, "Help"), bytes([5, 11, 0xF3]))
check("F3 carries field data", record(s, "F3"),
      bytes([5, 11, 0x33]) + e("AB   ") + e("    ") + e("BYP"))
# SOH: length 7, flag, reserved, resequence 0, error row 24, then the PF
# switches: PF24-17, PF16-9, PF8-1.  Mask F3 and F16.
soh = bytes([0x01, 7, 0x00, 0x00, 0x00, 24, 0x00, 0x80, 0x04])
s = panel(0x42, soh=soh)
s._type(s.screen.fields[0], "AB")
check("an SOH-masked F3 carries no field data", record(s, "F3"), bytes([5, 11, 0x33]))
check("an SOH-masked F16 carries no field data", record(s, "F16"), bytes([5, 11, 0xB4]))
check("an unmasked F4 still does", record(s, "F4"),
      bytes([5, 11, 0x34]) + e("AB   ") + e("    ") + e("BYP"))

print("Read MDT Fields (04 52)")
s = panel(0x52)
s._type(s.screen.fields[1], "XY")
check("SBA + data per modified field, trailing nulls left off", record(s),
      bytes([5, 11, 0xF1, 0x11, 6, 11]) + e("XY"))
s = panel(0x52)
check("no MDT on: cursor and AID only", record(s), bytes([5, 11, 0xF1]))
s = panel(0x52)
s.screen.put(s.screen._off(5, 11), 0x00)
s.screen.put(s.screen._off(5, 12), 0xC1)
s.screen.fields[0].mdt = True
check("an embedded null goes as a blank", record(s),
      bytes([5, 11, 0xF1, 0x11, 5, 11, 0x40, 0xC1]))

print("Read MDT Alternate (04 82)")
s = panel(0x82)
s.screen.put(s.screen._off(5, 12), 0xC1)
s.screen.fields[0].mdt = True
check("an embedded null is kept", record(s),
      bytes([5, 11, 0xF1, 0x11, 5, 11, 0x00, 0xC1]))

print("Control characters")
s = panel(0x52, cc1=0x40)
s._type(s.screen.fields[0], "AB")
s.sock = type("Sink", (), {"sendall": lambda self, data: None})()
s.press("Enter", wait_invite=0)
check("the read's CC1 reset the MDT flags once it was answered",
      bytes([int(s.screen.master_mdt())]), bytes([0]))
s = panel(0x52)
s._type(s.screen.fields[0], "AB")
s.sock = type("Sink", (), {"sendall": lambda self, data: None})()
s.press("Enter", wait_invite=0)
check("without a reset the MDT flag stays on",
      bytes([int(s.screen.fields[0].mdt)]), bytes([1]))

print("%d failure(s)" % failures)
sys.exit(1 if failures else 0)
