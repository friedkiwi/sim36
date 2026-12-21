#!/bin/sh
# A communications line, as SSP sees it.
#
# Every machine has line 1, one 2609 SDLC line with nothing connected.  Power-on describes
# it to SSP in the unit definition table, replacing the line records of the
# volume's own table, and the IPL's walk files it in low storage.  SSP's
# STATUS COMM then shows line 1's hardware configuration and refuses line 2,
# which the machine no longer has, with its own "line is not supported".
#
# The volume is attached as an overlay, so the rewritten table never reaches
# the image.  The console is driven from the monitor; nothing listens.
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

cat > "$TMP/run.sim" <<EOS
do $ROOT/test/advanced36-nolisten.sim
set machine ipl-type attend
attach disk0 $SIM36_VOLUME overlay
show devices
save config stdout
trace csp,comm
ipl
wait idle 120
trace off
console clear
console put 6 56 QSECOFR
console put 16 56 010196
console put 17 56 120000
console send Enter
wait idle 120
console send Enter
wait idle 120
console clear
console put 22 3 STATUS COMM
console send Enter
wait idle 120
console show
console clear
console send RollUp
wait idle 120
console show
quit
EOS

out=$("$SIM36" -c "$TMP/run.sim" 2>&1)
[ -n "$VERBOSE" ] && echo "$out"

check "show devices lists line 1            " 'line1                  sdlc  2609 CMN01 EIA-232/V.24  nothing connected'
# Line 1 is every machine's default line, so `save config` leaves it out.
if printf '%s\n' "$out" | grep -q '^set line1 '; then
    echo "  save config leaves the default line out FAIL"; fail=$((fail + 1))
else
    echo "  save config leaves the default line out PASS"; pass=$((pass + 1))
fi
check "save config writes what differs       " 'set machine ipl-type attend'
check "power-on replaces the volume's lines  " 'its line records were replaced by the configured line(s) [1]'
check "walk: line 1 record, bits filed      " '0820/0821/0822 |= 80 (unit bit), interface code EC -> 086F |= 80'
check "STATUS COMM shows line 1             " "console: PUT 1,75 ' 1'"
check "line 1 hardware is EIA/CCITT         " "console: PUT 3,34 'EIA/CCITT"
check "line 2 is shown next                 " "console: PUT 1,75 ' 2'"
check "line 2 is refused by SSP             " 'SYS-2196  This line is not supported.'

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
