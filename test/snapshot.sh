#!/bin/sh
# The native checkpoint: save a constructed machine, mutate it, load the
# checkpoint back and prove main storage, the architectural registers and the
# execution counter are restored exactly; then prove a loaded checkpoint
# resumes, and that `start` at the idle wait resumes through the idle park.
set -u
cd "$(dirname "$0")/.."
. test/gate-common.sh

snapshot="$TMP/machine.s36"
cat >"$TMP/snapshot.sim" <<EOF
do $ROOT/test/advanced36-nolisten.sim
attach disk0 $SIM36_VOLUME ro
ipl
wait idle 30
stop
show cpu
poke F0000 5A
snapshot save $snapshot
set iar 1234
poke F0000 00
show cpu
snapshot load $snapshot
show cpu
dump F0000 1
quit
EOF

out=$("$SIM36" -c "$TMP/snapshot.sim" 2>&1)
rcheck() {   # rcheck <name> <basic-regex>
    if echo "$out" | grep -q "$2"; then
        echo "ok - $1"; pass=$((pass + 1))
    else
        echo "not ok - $1"; fail=$((fail + 1))
    fi
}

rcheck "native checkpoint is saved" "snapshot: saved .* (constructed)"
rcheck "test mutation reached the live machine" "IAR 1234"
rcheck "checkpoint reconstructs a machine" "snapshot: restored constructed machine"
rcheck "main storage was restored byte-exactly" "0f0000  5a"
restored=$(echo "$out" | grep '^IAR ' | tail -1)
if echo "$restored" | grep -q '^IAR 1C11 '; then
    echo "ok - architectural IAR was restored"; pass=$((pass + 1))
else
    echo "not ok - architectural IAR was restored ($restored)"; fail=$((fail + 1))
fi
saved_count=$(echo "$out" | sed -n 's/^stopped=.*instructions=\([0-9][0-9]*\).*/\1/p' | head -1)
restored_count=$(echo "$out" | sed -n 's/^stopped=.*instructions=\([0-9][0-9]*\).*/\1/p' | tail -1)
if [ -n "$saved_count" ] && [ "$saved_count" = "$restored_count" ] &&
   echo "$out" | grep -q "restored constructed machine at IAR 1C11 after $saved_count guest instruction"; then
    echo "ok - execution counter was restored"; pass=$((pass + 1))
else
    echo "not ok - execution counter was restored (saved=$saved_count restored=$restored_count)"; fail=$((fail + 1))
fi

# Resume after load.  An attended IPL on an overlay attach is checkpointed
# part way, with the IPL's disk writes so far held only in memory, and the
# checkpoint is loaded back and STARTED: the restored machine must finish
# the IPL to the SIGN ON panel on the deterministic instruction stream.
# Then `stop` and `start` at that idle wait must re-enter the idle park
# rather than run stale registers, so the operator's answer reaches the
# guest's own date check.  (A checkpoint cannot be taken at the panel
# itself: its PUT-with-invite is outstanding.)
mid="$TMP/mid-ipl.s36"
cat >"$TMP/resume.sim" <<SIM
do $ROOT/test/advanced36-nolisten.sim
set machine ipl-type attend
attach disk0 $SIM36_VOLUME overlay
ipl pause
step 40000
snapshot save $mid
snapshot load $mid
start
wait idle 120
stop
start
console put 6 56 QSECOFR
console put 16 56 010196
console put 17 56 120000
console send Enter
wait idle 120
stop
quit
SIM
out=$("$SIM36" -c "$TMP/resume.sim" 2>&1)
rcheck "mid-IPL checkpoint is saved" "snapshot: saved .*mid-ipl.s36 (constructed)"
rcheck "mid-IPL checkpoint is restored" "snapshot: restored constructed machine at IAR .* after 40000 guest instruction"
out=$(echo "$out" | sed -n '/snapshot: restored constructed machine/,$p')
rcheck "the restored machine reaches the SIGN ON panel" "console: PUT 1,39 'SIGN ON"
rcheck "resume follows the deterministic stream" "wait: guest is idle after 51458 instruction(s)"
rcheck "start at the idle wait takes the operator's answer" "console: sent ENTER with 6,56='QSECOFR'"
rcheck "the guest validates the date and repaints" "SYS-5519 Date or Time changed"
rcheck "start at the idle wait ran no stale registers" "wait: guest is idle after 58444 instruction(s)"

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
