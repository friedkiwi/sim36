#!/bin/sh
# The native checkpoint: save a constructed machine, mutate it, load the
# checkpoint back and prove main storage, the architectural registers and the
# execution counter are restored exactly; then prove a loaded checkpoint
# resumes on the same instruction stream as a machine that was never saved,
# in this process and in a fresh one, and that `start` at the idle wait
# resumes through the idle park.  Every expected value is taken from the
# machine itself or from another run, never pinned to one volume.
set -u
cd "$(dirname "$0")/.."
. test/gate-common.sh
. test/console-signon-fields.sh

rcheck() {   # rcheck <name> <basic-regex>
    if echo "$out" | grep -q "$2"; then
        echo "ok - $1"; pass=$((pass + 1))
    else
        echo "not ok - $1"; fail=$((fail + 1))
    fi
}
same() {     # same <name> <a> <b>: the two values agree and are not empty
    if [ -n "$2" ] && [ "$2" = "$3" ]; then
        echo "ok - $1"; pass=$((pass + 1))
    else
        echo "not ok - $1 ('$2' against '$3')"; fail=$((fail + 1))
    fi
}

# The machine: the shared definition, which presents an Advanced/36.  On an
# autoinstall volume the model is the one the volume's own table records
# instead: SSP 5.1 (r5.1) refuses to run on an Advanced/36 identity and stops
# with MIC 0239 before its SIGN ON panel.
machine="$TMP/machine.sim"
{
    printf '%s\n' "do $ROOT/test/advanced36-nolisten.sim"
    case ${SIM36_VOLUME_RELEASE:-licensed} in
      licensed) ;;
      *) printf '%s\n' "set machine model auto" ;;
    esac
} > "$machine"

snapshot="$TMP/machine.s36"
cat >"$TMP/snapshot.sim" <<EOF
do $machine
attach disk0 $SIM36_VOLUME ro
ipl
wait idle 30
stop
show cpu
poke F0000 5A
save snapshot $snapshot
set iar 1234
poke F0000 00
show cpu
load snapshot $snapshot
show cpu
dump F0000 1
quit
EOF

out=$("$SIM36" -c "$TMP/snapshot.sim" 2>&1)
rcheck "native checkpoint is saved" "snapshot: saved .* (constructed)"
rcheck "test mutation reached the live machine" "IAR 1234"
rcheck "checkpoint reconstructs a machine" "snapshot: restored constructed machine"
rcheck "main storage was restored byte-exactly" "0f0000  5a"
saved_regs=$(echo "$out" | grep '^IAR ' | head -1)
restored_regs=$(echo "$out" | grep '^IAR ' | tail -1)
same "architectural registers were restored" "$saved_regs" "$restored_regs"
saved_iar=$(echo "$saved_regs" | sed -n 's/^IAR \([0-9A-F]*\) .*/\1/p')
saved_count=$(echo "$out" | sed -n 's/^stopped=.*instructions=\([0-9][0-9]*\).*/\1/p' | head -1)
restored_count=$(echo "$out" | sed -n 's/^stopped=.*instructions=\([0-9][0-9]*\).*/\1/p' | tail -1)
same "execution counter was restored" "$saved_count" "$restored_count"
rcheck "the load reports the saved IAR and count" \
       "restored constructed machine at IAR $saved_iar after $saved_count guest instruction"

# Resume after load.  An attended IPL on an overlay attach is checkpointed
# part way (three quarters of the way to the SIGN ON panel, measured by a
# first run, since releases differ), with the IPL's disk writes so far held
# only in memory.  Three machines then run on to the panel, stop
# and start at its idle wait, and take the operator's answer:
#   straight - never saved;
#   reloaded - saved and loaded back in the same process;
#   fresh    - the checkpoint file loaded by a new process.
# All three must follow one instruction stream.  (A checkpoint cannot be
# taken at the panel itself: its PUT-with-invite is outstanding.)
cat >"$TMP/probe.sim" <<SIM
do $machine
set machine ipl-type attend
attach disk0 $SIM36_VOLUME overlay
ipl
wait idle 120
show console fields
stop
quit
SIM
probe=$("$SIM36" -c "$TMP/probe.sim" 2>&1)
if ! console_signon_fields "$probe"; then
    echo "not ok - the SIGN ON panel's fields were found"
    echo "$pass passed, $((fail + 1)) failed"
    exit 1
fi
panel=$(echo "$probe" | sed -n 's/^wait: guest is idle after \([0-9]*\) instruction.*/\1/p' | head -1)

mid="$TMP/mid-ipl.s36"
continue_to_answer() {
    echo "start"
    echo "wait idle 120"
    echo "stop"
    echo "start"
    console_signon_answer
    echo "wait idle 120"
    echo "stop"
    echo "show cpu"
    echo "quit"
}
run_from() {   # run_from <how the machine reaches the checkpoint>
    { printf '%s\n' "do $machine"; printf '%s\n' "$1"; continue_to_answer; } > "$TMP/resume.sim"
    "$SIM36" -c "$TMP/resume.sim" 2>&1
}
part=$((panel * 3 / 4))
at_part="set machine ipl-type attend
attach disk0 $SIM36_VOLUME overlay
ipl pause
step $part"
straight=$(run_from "$at_part")
reloaded=$(run_from "$at_part
save snapshot $mid
load snapshot $mid")
fresh=$(run_from "load snapshot $mid")

out=$reloaded
rcheck "mid-IPL checkpoint is saved" "snapshot: saved .*mid-ipl.s36 (constructed)"
rcheck "mid-IPL checkpoint is restored" "snapshot: restored constructed machine at IAR .* after $part guest instruction"
out=$fresh
rcheck "a new process restores the mid-IPL checkpoint" \
       "snapshot: restored constructed machine at IAR .* after $part guest instruction"
for name in straight reloaded fresh; do
    eval "out=\$$name"
    out=$(echo "$out" | sed -n '/^IPL paused\|snapshot: restored constructed machine/,$p')
    rcheck "$name: the machine reaches the SIGN ON panel" "console: PUT 1,39 'SIGN ON"
    rcheck "$name: start at the idle wait takes the operator's answer" \
           "console: sent ENTER with ${SIGNON_USER% *},${SIGNON_USER#* }='QSECOFR'"
    if echo "$out" | sed -n '/^console: sent ENTER/,/^wait: guest is idle/p' | grep -q '^console: PUT'; then
        echo "ok - $name: the guest processes the answer and repaints"; pass=$((pass + 1))
    else
        echo "not ok - $name: the guest processes the answer and repaints"; fail=$((fail + 1))
    fi
done

counts() { printf '%s\n' "$1" | sed -n 's/^wait: guest is idle after \([0-9]*\) instruction.*/\1/p' | tr '\n' ' '; }
regs() { printf '%s\n' "$1" | grep '^IAR ' | tail -1; }
screen() { printf '%s\n' "$1" | sed -n '/^console: sent ENTER/,$p' | grep '^console: PUT'; }
echo "  idle waits: attended IPL $panel; straight $(counts "$straight")/ reloaded $(counts "$reloaded")/ fresh $(counts "$fresh")"
same "stepping and starting reach the panel where a plain IPL does" "$(counts "$straight" | cut -d' ' -f1)" "$panel"
same "a reloaded checkpoint resumes on the uninterrupted stream" "$(counts "$reloaded")" "$(counts "$straight")"
same "a checkpoint loaded by a new process resumes on the same stream" "$(counts "$fresh")" "$(counts "$straight")"
same "start at the idle wait ran no stale registers" "$(regs "$reloaded")|$(regs "$fresh")" "$(regs "$straight")|$(regs "$straight")"
if [ "$(screen "$reloaded")" = "$(screen "$straight")" ] && [ "$(screen "$fresh")" = "$(screen "$straight")" ]; then
    echo "ok - all three repaint the same console"; pass=$((pass + 1))
else
    echo "not ok - all three repaint the same console"; fail=$((fail + 1))
fi

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
