#!/bin/sh
# Two System/36 guests talking APPC to each other through the snusnu QA
# concentrator.
#
# Both guests boot from SIM36_COMMS_VOLUME, each with its own overlay, so
# nothing reaches the image.  Each one is reconfigured with CNFIGICF first.
#
# Guest A, router QAALICE, CP QAALICE.RMTLOC:
#   - line member APPCLINE: SDLC primary, station XID 05D02;
#   - remote system REMSYS: station address 01, block 03E, XID 05D01;
#   - APPCSUBS: local location RMTLOC, remote location LOCLOC on REMSYS.
#   - The line's snusnu partner is QABOB.LOCLOC.
#
# Guest B, router QABOB, CP QABOB.LOCLOC:
#   - the volume's own members (secondary, station XID 05D01, LOCLOC to
#     RMTLOC);
#   - one change: REMSYS's block ID becomes 03E.  Every System/36 sends 03E
#     in its XID3, and SSP rejects a partner whose block does not match.
#
# B enables first and waits for contact.  A enables, sends its XID3, which
# opens the circuit to QABOB.LOCLOC, and contacts B.  Then STRTGRP LOCLOC on
# A carries the following over the concentrator, which does not care that
# both ends are System/36s:
#   - the SNASVCMG BIND;
#   - CNOS;
#   - the user-session BINDs.
# STATUS APPC,LOCLOC on A then shows the group started.
#
# SIM36_COMMS_VOLUME  a System/36 volume whose #CNFGLIB holds APPCLINE and
#                     APPCSUBS, as test/comm-enable.sh describes;
#                     unset -> the gate is skipped
# SNUSNU_DIR          snusnu checkout (default: a sibling ../snusnu)
# SNUSNU_QA_PORT      the QA concentrator's listen port (default: a free
#                     port the gate picks)
#
# The gate runs on the host network (it is labelled `network`), so another
# suite's copy of this gate may be running on the same machine.  A fixed port
# would let the second concentrator fail to bind while its guests log in to
# the first one: two QAALICE and two QABOB routers on one concentrator, and
# A's XID3 reaches the other suite's B.  The gate therefore takes a free port,
# and checks that its own concentrator is the one listening there.
#
# Exits 77 (skipped) without Go, a snusnu checkout or the volume.  The two
# tokens are published QA fixture values (snusnu concentrator/QA.md).  They
# are passed through files.
set -e
cd "$(dirname "$0")/.."
if [ -z "${SIM36_COMMS_VOLUME:-}" ]; then
  echo "SKIP: no communications volume (set SIM36_COMMS_VOLUME)"
  exit 77
fi
if ! command -v go >/dev/null 2>&1; then
  echo "SKIP: Go is not installed"
  exit 77
fi
snusnu=${SNUSNU_DIR:-$PWD/../snusnu}
if [ ! -d "$snusnu/concentrator/cmd/snusnu-concentrator-qa" ]; then
  echo "SKIP: no snusnu checkout at $snusnu (set SNUSNU_DIR)"
  exit 77
fi
SIM36_VOLUME=$SIM36_COMMS_VOLUME
. test/gate-common.sh
py=${PYTHON:-python3}
free_port() {
  "$py" -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'
}
# Exit 0 once something accepts on 127.0.0.1:<port>.
accepts() {
  "$py" -c 'import socket, sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 0.5).close()' "$1" 2>/dev/null
}

if ! (cd "$snusnu/concentrator" && go build -o "$TMP/qa" ./cmd/snusnu-concentrator-qa) >"$TMP/build.log" 2>&1; then
  cat "$TMP/build.log"
  echo "SKIP: the QA concentrator does not build here"
  exit 77
fi
# Our concentrator is running.  An exited one stays a zombie that kill -0
# still finds, so its log is read too: a failed listen is logged there.
qa_alive() {
  kill -0 $qa 2>/dev/null && ! grep -q 'listen tcp' "$TMP/qa.log"
}
qa=
guest_b=
trap 'kill $qa $guest_b 2>/dev/null; wait $qa $guest_b 2>/dev/null; rm -rf "$TMP"' EXIT
# Start the concentrator; it is ours once it is alive and its port accepts.
# A port taken between free_port and the bind makes it exit: take another.
for _ in 1 2 3; do
  port=${SNUSNU_QA_PORT:-$(free_port)}
  (cd "$TMP" && export TMPDIR="$TMP" && exec "$TMP/qa" -listen "127.0.0.1:$port" -origin "http://localhost:$port") \
      >"$TMP/qa.log" 2>&1 &
  qa=$!
  for _ in $(seq 1 100); do
    qa_alive || break
    accepts "$port" && break
    sleep 0.1
  done
  # Another server on the port also accepts; ours then exits on the bind.
  sleep 0.5
  if qa_alive && accepts "$port"; then
    break
  fi
  kill $qa 2>/dev/null || true; wait $qa 2>/dev/null || true
  qa=
  [ -n "${SNUSNU_QA_PORT:-}" ] && break
done
if [ -z "$qa" ]; then
  cat "$TMP/qa.log"
  echo "FAIL: the QA concentrator does not listen on 127.0.0.1:$port"
  exit 1
fi
umask 077
printf '%s\n' "qa-alice-router-token-1234567890" >"$TMP/alice.token"
printf '%s\n' "qa-bob-router-token-1234567890" >"$TMP/bob.token"

# Sign on, then open CNFIGICF member <name> in #CNFGLIB for edit and step
# from panel 2.0 to panel 12.0 (line member) or 21.0 (subsystem member).
signon_and_edit() {
cat <<EOS
do $ROOT/test/advanced36-nolisten.sim
set machine ipl-type attend
attach disk0 $SIM36_VOLUME overlay
$1
ipl
wait idle 120
console clear
console put 6 56 QSECOFR
console put 16 56 010196
console put 17 56 120000
console send Enter
wait idle 120
console send Enter
wait idle 120
console clear
console put 22 3 CNFIGICF
console send Enter
wait idle 120
console clear
console put 4 67 APPCLINE
console put 6 67 #CNFGLIB
console put 14 67 2
console send Enter
wait idle 120
console clear
console send Enter
wait idle 120
console clear
console send Enter
wait idle 120
EOS
}

# Guest B: panel 12.0 as it is; 12.5, edit REMSYS; 13.0, block 03E.
cat > "$TMP/b.sim" <<EOS
$(signon_and_edit "set line1 snusnu ws://127.0.0.1:$port/router/v1/ws
set line1 snusnu-token file:$TMP/bob.token
set line1 snusnu-cp QABOB.LOCLOC")
console clear
console send Enter
wait idle 120
console clear
console put 11 4 2
console send Enter
wait idle 120
console show
console clear
console put 9 67 03E
console send Enter
wait idle 120
console clear
console send F7
wait idle 120
console clear
console send F7
wait idle 120
trace comm
console clear
console put 22 3 ENABLE APPCSUBS,#CNFGLIB,1
console send Enter
wait idle 120
wait 240
quit
EOS

# Guest A: panel 12.0 primary, XID 05D02 (which zeroes the remote systems);
# 12.5, create REMSYS; 13.0, address 01, XID 05D01 (block 03E is the
# default); Cmd7 and the warning; then APPCSUBS: 21.0, 22.0 RMTLOC, 29.0
# create LOCLOC on REMSYS.
cat > "$TMP/a.sim" <<EOS
$(signon_and_edit "set line1 snusnu ws://127.0.0.1:$port/router/v1/ws
set line1 snusnu-token file:$TMP/alice.token
set line1 snusnu-cp QAALICE.RMTLOC
set line1 snusnu-partner QABOB.LOCLOC")
console clear
console put 3 67 1
console put 17 67 05D02
console send Enter
wait idle 120
console clear
console send Enter
wait idle 120
console clear
console put 6 67 1
console put 7 67 REMSYS
console send Enter
wait idle 120
console clear
console put 7 67 01
console put 11 67 05D01
console send Enter
wait idle 120
console show
console clear
console send F7
wait idle 120
console clear
console send Enter
wait idle 120
console clear
console put 4 67 APPCSUBS
console put 6 67 #CNFGLIB
console put 14 67 2
console send Enter
wait idle 120
console clear
console send Enter
wait idle 120
console clear
console send Enter
wait idle 120
console clear
console send Enter
wait idle 120
console clear
console put 4 67 RMTLOC
console send Enter
wait idle 120
console clear
console put 6 67 1
console put 7 67 LOCLOC
console put 8 67 REMSYS
console send Enter
wait idle 120
console show
console clear
console send F7
wait idle 120
console clear
console send F7
wait idle 120
wait 20
trace comm-data
console clear
console put 22 3 ENABLE APPCSUBS,#CNFGLIB,1
console send Enter
wait idle 120
wait 20
console clear
console put 22 3 STRTGRP LOCLOC
console send Enter
wait idle 120
wait 20
trace off
console clear
console put 22 3 STATUS APPC,LOCLOC
console send Enter
wait idle 120
console show
quit
EOS

"$SIM36" -c "$TMP/b.sim" >"$TMP/b.log" 2>&1 &
guest_b=$!
out=$("$SIM36" -c "$TMP/a.sim" 2>&1)
kill "$guest_b" 2>/dev/null || true
wait "$guest_b" 2>/dev/null || true
guest_b=
[ -n "$VERBOSE" ] && { echo "$out"; echo "-- guest B"; cat "$TMP/b.log"; echo "-- concentrator"; cat "$TMP/qa.log"; }

check "A's new REMSYS has block 03E          " "console: PUT 9,67 '03E'"
check "A's REMSYS gets XID 05D01             " "sent ENTER with 7,67='01' 11,67='05D01'"
check "A's line opens over snusnu            " 'line1: SDLC line opened by the system (2609 CMN01), carried by line1 snusnu'
check "A is enabled as the primary           " 'line 1 enabled as primary station'
check "A sends the SNASVCMG BIND             " 'D9 D4 E3 D3 D6 C3 40 40'
check "B answers it: RSP(BIND)               " 'EB 80 00 31 00 13 07 B0 B0 50 | B1 07 07 85 85 87'
check "A sends CNOS                          " '12 10 02 00'
check "B accepts CNOS                        " '12 10 0A'
check "the group is started                  " "console: PUT 7,11 'Started    '"
a_out=$out
out=$(cat "$TMP/b.log")
check "B's REMSYS is set to block 03E        " "sent ENTER with 9,67='03E'"
check "B is contacted as the secondary       " 'SNRM received'
if echo "$a_out$out" | grep -q "router-token"; then
  echo "  the tokens never appear FAIL"; fail=$((fail + 1))
else
  echo "  the tokens never appear PASS"; pass=$((pass + 1))
fi

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
