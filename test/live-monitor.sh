#!/bin/sh
# The monitor stays usable while the machine runs: inspect, type into the
# console panel the guest is waiting on, and answer it, with no instruction-
# count guess anywhere.
#
# The first run IPLs attended and inspects the running machine; the SIGN ON
# panel's fields are read off its field table, not assumed, because releases
# lay the panel out differently.  Two more runs answer the panel.  The guest
# must follow the same instruction stream each time: both runs reach the
# panel and the idle wait after the answer at the same counts as each other,
# and the panel's count matches the inspection run's.  The counts are
# compared between runs, never with a number pinned to one volume.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$here"
. test/probe-common.sh
. test/console-signon-fields.sh
instantiate default-machine

cat > "$TMP/inspect.sim" <<'EOF'
; Everything below `ipl` runs WHILE the guest execution thread is executing.
;
; ipl-type attend paints the console SIGN ON panel, which is the case that
; needs an operator: the machine is parked waiting on a console read.
set machine ipl-type attend
ipl
show status
wait idle 120
; Inspection, from the monitor thread, of a machine nobody stopped.
show status
show cpu
console fields
stop
quit
EOF
out=$("$SIM36" -c "$TMP/default-machine.sim" -s "$TMP/inspect.sim" 2>&1)

check "ipl returns to the prompt instead of owning it" \
      "execution: IPL started"
check "the monitor answers while the guest thread runs" \
      "machine running"
check "wait idle syncs on a condition, not an instruction count" \
      "wait: guest is idle after"
check "the attended SIGN ON panel reached the console" \
      "console: PUT 1,39 'SIGN ON"
check "the field table is readable while running" \
      "console: field "
check "stop leaves execution at a safe point" \
      "execution: stopped after"
panel=$(echo "$out" | sed -n 's/^wait: guest is idle after \([0-9]*\) instruction.*/\1/p' | head -1)

if ! console_signon_fields "$out"; then
    echo "  the SIGN ON panel's fields were not found (user '$SIGNON_USER' date '$SIGNON_DATE' time '$SIGNON_TIME')"
    echo "$pass passed, $((fail + 1)) failed"
    exit 1
fi
echo "  SIGN ON fields: user $SIGNON_USER, date $SIGNON_DATE, time $SIGNON_TIME"

{
    echo "set machine ipl-type attend"
    echo "ipl"
    echo "wait idle 120"
    echo "; Answer the panel the running machine is waiting on."
    console_signon_answer
    echo "wait idle 120"
    echo "show cpu"
    echo "stop"
    echo "quit"
} > "$TMP/answer.sim"
first=$("$SIM36" -c "$TMP/default-machine.sim" -s "$TMP/answer.sim" 2>&1)
second=$("$SIM36" -c "$TMP/default-machine.sim" -s "$TMP/answer.sim" 2>&1)

out=$first
user_row=${SIGNON_USER% *}; user_col=${SIGNON_USER#* }
check "typing into a running machine's field works" \
      "console: typed 'QSECOFR' at $user_row,$user_col"
check "the operator response is submitted to the running guest" \
      "console: sent ENTER with $user_row,$user_col='QSECOFR'"
check "and the machine stops at the guest's own idle wait" \
      "nudspchA's no-task exit (c180e04c)"

# The running guest consumed the answer: it wrote to the console after the
# ENTER and before it went idle again.  Not an emulator-side echo.
repaint() {   # the console output between the ENTER and the next idle wait
    printf '%s\n' "$1" | sed -n '/^console: sent ENTER/,/^wait: guest is idle/p' | grep '^console: PUT' || true
}
if [ -n "$(repaint "$first")" ]; then
    echo "  the running guest processes the answer and repaints PASS"; pass=$((pass + 1))
else
    echo "  the running guest processes the answer and repaints FAIL"; fail=$((fail + 1))
fi

counts() { printf '%s\n' "$1" | sed -n 's/^wait: guest is idle after \([0-9]*\) instruction.*/\1/p' | tr '\n' ' '; }
first_counts=$(counts "$first"); second_counts=$(counts "$second")
echo "  idle waits: inspection $panel; answering runs $first_counts/ $second_counts"
if [ -n "$panel" ] && [ "${first_counts%% *}" = "$panel" ] && [ "${second_counts%% *}" = "$panel" ]; then
    echo "  asynchronous IPL follows the same instruction stream every run PASS"; pass=$((pass + 1))
else
    echo "  asynchronous IPL follows the same instruction stream every run FAIL"; fail=$((fail + 1))
fi
if [ "$(echo $first_counts | wc -w)" -eq 2 ] && [ "$first_counts" = "$second_counts" ]; then
    echo "  answering the panel follows the same instruction stream every run PASS"; pass=$((pass + 1))
else
    echo "  answering the panel follows the same instruction stream every run FAIL"; fail=$((fail + 1))
fi
if [ "$(repaint "$first")" = "$(repaint "$second")" ] &&
   [ "$(echo "$first" | grep '^IAR ')" = "$(echo "$second" | grep '^IAR ')" ]; then
    echo "  both runs repaint the same panel and stop with the same registers PASS"; pass=$((pass + 1))
else
    echo "  both runs repaint the same panel and stop with the same registers FAIL"; fail=$((fail + 1))
fi

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
