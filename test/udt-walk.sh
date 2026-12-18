#!/bin/sh
# The control processor's unit definition table walk, asserted byte for byte.
#
# The walk reads the device records at 0-based sector 26 and derives a few
# dozen bytes of guest low storage from them.  Every value below was computed
# by hand from the record contents and the decoded arms, so a walk that runs
# and writes something else is caught here rather than three thousand
# instructions later.  These are the records every volume's table has: the
# system entry, the work station controller, disk, diskette, tape and the
# communications lines.  The arms only an Advanced/36's own table reaches
# (the LAN unit, the CSP and MSP storage records) are unit tests on
# synthetic tables in tests/CspTests.cpp, so the count of records and where
# each one starts are taken from the walk's own trace, not pinned.  The volume is pinned READ-ONLY: `ipl pause` performs
# the control storage IPL and starts the MSP without executing an
# instruction, so nothing needs to write.  The volume's own table declares
# communications lines 1 and 2; the machine is given the same two lines, so
# power-on keeps the volume's records (a machine's configured lines replace
# them, and by default it has line 1 only).
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

cat > "$TMP/run.sim" <<EOS
do $ROOT/test/advanced36-nolisten.sim
attach disk0 $SIM36_VOLUME ro
set line2 sdlc
trace csp
ipl pause
dump 080B 1
dump 0820 3
dump 0849 2
dump 0850 2
dump 086B 2
dump 086E 2
dump 0870 10
dump 0898 6
dump 08B0 3
dump 08B6 1
dump 08BC 2
dump 08BF 8
dump 08DB 5
dump 08E0 1
dump 097F 2
dump 0A7B 9
quit
EOS

out=$("$SIM36" -c "$TMP/run.sim" 2>&1)
[ -n "$VERBOSE" ] && echo "$out"
checkre() {   # checkre <name> <extended regex>
  if echo "$out" | grep -qE -- "$2"; then
    echo "  $1 PASS"; pass=$((pass + 1))
  else
    echo "  $1 FAIL  (no match: $2)"; fail=$((fail + 1))
  fi
}

# The walk is consistent with itself: it walked as many records as it
# traced, each starting where the one before ended, and stopped at the end
# of the last.
walk=$(echo "$out" | awk '
  / UDT: record [0-9]+ at \+[0-9]+, / {
    for (i = 1; i <= NF; i++) {
      if ($i == "record") n = $(i + 1)
      if ($i == "at") at = substr($(i + 1), 2, length($(i + 1)) - 2)
      if ($i ~ /^bytes/ && $(i - 1) ~ /^[0-9]+$/) len = $(i - 1)
    }
    if (n + 0 != count + 1 || at + 0 != end + 0) bad = bad " record " n " at +" at "(expected +" end ")"
    count = n; end = at + len
  }
  / UDT: [0-9]+ record\(s\) walked, / { walked = $3; bytes = $6; sub(/,$/, "", bytes) }
  END { print count, end, walked, bytes, bad }')
set -- $walk
if [ $# -eq 4 ] && [ "$1" -gt 0 ] && [ "$1" = "$3" ] && [ "$2" = "$4" ]; then
  echo "  walk: $1 records, $2 bytes, contiguous     PASS"; pass=$((pass + 1))
else
  echo "  walk: records contiguous, count agrees  FAIL  ($walk)"; fail=$((fail + 1))
fi

check "system entry: 0850 = 89, 0851 = 1 disk" '000850  89 01'
check "system entry: 084A = configure[7]     " '000849  45 31'
check "system entry: 08BF..08C2 = name[5..8] " '0008bf  e2 d5 61 f1'
check "system entry: 0898..089D = name[9..14]" '000898  f0 f5 f9 f0 d4 c7'
check "system entry: 08B0 bit 40 stays clear " 'configure[8]=80 -> 08B0 bit 40 clear'
check "system entry: 08E0 hosted M36 bit      " '0008e0  80'
check "class 40: 080B = 9F                   " '00080b  9f'
check "class C0: 097F / 0980 = 10 00         " '00097f  10 00'
check "class C0: 0849 |= configure[0] = 45   " '000849  45'
# 08B1 = 10 (class 40) | 20 (B2); 08B2 = 80 (class 40) | 40 (class C0).
# 08B0 is 08 only where a LAN or device-id-71 arm ran, which only some
# tables have, so its expected value is taken from the arms the walk traced:
# 04 before the walk, cleared by the diskette arm, 08 from a LAN or id-71
# arm, 40 from the system entry.
b0=0
echo "$out" | grep -qF '08B0 |= 04 before the walk' && b0=$((b0 | 4))
echo "$out" | grep -qF '08B0 &= ~04' && b0=$((b0 & ~4))
echo "$out" | grep -qF '08B0 |= 08' && b0=$((b0 | 8))
echo "$out" | grep -qF '08B0 bit 40 SET' && b0=$((b0 | 64))
check "class arms: 08B0 08B1 08B2            " "$(printf '0008b0  %02x 30 c0' "$b0")"
check "comm: 0870..0879, units 1 and 2       " '000870  01 4a ec 00 15 01 4a ec 00 15'
checkre "disk: 0851 = 1 unit                   " 'UDT: record [0-9]+ at \+[0-9]+, id A7 class [0-9A-F]{2} unit [0-9A-F]{2}, [0-9]+ bytes -> disk \(c18324e4\): 0851 -> 1;'
check "disk: record+3 = 01 selects no slot   " 'record+3 = 01 -> no address slot'
check "disk: 0A7B..0A83 stay zero            " '000a7b  00 00 00 00 00 00 00 00 00'
check "tape: 08BC = 0A (08 | 02)             " '0008bc  0a 89'
check "tape: 08B6 stays zero, one unit only  " '0008b6  00'
check "diskette: 08B0 bit 04 cleared         " 'diskette (c1832008): 08B0 &= ~04'
check "ignored: 3487 console (id C2)         " 'id C2 class C0, 43 bytes -> ignored (B3..D1 have no arm)'
check "08C3 = getMaxDevices, and IS written  " 'UDT: 08C3 = 64'
check "08C3 holds 40 hex in low storage      " '0008bf  e2 d5 61 f1 40 00 00 00'
check "comm: 0820..0822 |= unit bits 80|40   " '000820  c0 c0 c0'
check "comm: interface EC -> 086F |= 80|40   " '00086e  00 c0'
check "comm: unit 1 trace names its bit      " '0820/0821/0822 |= 80 (unit bit), interface code EC -> 086F |= 80'

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
