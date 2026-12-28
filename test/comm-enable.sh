#!/bin/sh
# ENABLE of an APPC subsystem on the default communications line.
#
# Every machine has line 1 with nothing connected.  SSP's ENABLE opens it
# with an SVC 44 line open (PL).  The A/36 first runs the SSP module #CARW,
# which builds the line's descriptor on system queue header 5F, then answers
# PL+8 = 00 whether or not anything is at the other end.  The APPC line task
# then enables the line (operation 10) as a secondary station, which waits
# for a primary to call, and the subsystem is enabled: STATUS SUBSYS shows
# APPCSUBS "Enabled", not communicating.  DISABLE and a second ENABLE then
# open the line again: the detach releases #CARW's descriptor.
# With the snusnu QA concentrator running (SNUSNU_DIR names a snusnu checkout
# and Go is installed), a second run attaches line 1 to it and checks that
# the link comes up when SSP opens the line.
#
# SIM36_COMMS_VOLUME  a System/36 volume whose #CNFGLIB holds an APPC
#                     subsystem member APPCSUBS on an SDLC line member, as
#                     CNFIGICF creates them; unset -> the gate is skipped
# SNUSNU_DIR          snusnu checkout for the QA concentrator (optional)
# SNUSNU_QA_CONCENTRATOR  a QA concentrator already built from it, for a
#                     sandbox where Go cannot run, such as the private network
#                     namespace with a snap-packaged Go (optional)
# SNUSNU_QA_PORT      its listen port (default 18082)
#
# The port is fixed, so ctest runs the gate in a private network namespace
# (BINDS_PORTS) where it can, else on the shared port lock.
#
# The volume is attached as an overlay, so nothing reaches the image.  The
# console is driven from the monitor; no 5250 listener is opened.
set -e
cd "$(dirname "$0")/.."
if [ -z "${SIM36_COMMS_VOLUME:-}" ]; then
  echo "SKIP: no communications volume (set SIM36_COMMS_VOLUME)"
  exit 77
fi
SIM36_VOLUME=$SIM36_COMMS_VOLUME
. test/gate-common.sh

run_enable() {   # run_enable <extra monitor lines>
cat > "$TMP/run.sim" <<EOS
do $ROOT/test/advanced36-nolisten.sim
set machine ipl-type attend
attach disk0 $SIM36_VOLUME overlay
$1
show devices
ipl
wait idle 120
clear console
put console 6 56 QSECOFR
put console 16 56 010196
put console 17 56 120000
send console Enter
wait idle 120
send console Enter
wait idle 120
clear console
put console 22 3 STATUS COMM
send console Enter
wait idle 120
show console
trace comm
clear console
put console 22 3 ENABLE APPCSUBS,#CNFGLIB,1
send console Enter
wait idle 120
wait 5
trace off
clear console
put console 22 3 STATUS SUBSYS
send console Enter
wait idle 120
show console
show comm
trace comm
clear console
put console 22 3 DISABLE APPCSUBS
send console Enter
wait idle 120
wait 5
clear console
put console 22 3 ENABLE APPCSUBS,#CNFGLIB,1
send console Enter
wait idle 120
wait 5
trace off
show comm
quit
EOS
"$SIM36" -c "$TMP/run.sim" 2>&1
}

out=$(run_enable "")
[ -n "$VERBOSE" ] && echo "$out"
check "line 1 is there by default            " 'line1                  sdlc  2609 CMN01 EIA-232/V.24  nothing connected'
check "STATUS COMM shows line 1             " "console: PUT 1,75 ' 1'"
check "ENABLE opens line 1 with a PL        " 'PL line open, line +9=1 kind +7=90'
check "the open runs #CARW first           " 'line 1 open waits for #CARW'
check "#CARW builds the line descriptor     " '#CARW returned +3=30, line descriptor'
check "the open is good: PL+8 = 00          " 'complete: PL+8=00, code 0 - line 1 open'
check "the console says so                  " 'line1: SDLC line opened by the system (2609 CMN01), nothing connected'
check "the line task enables the line       " 'IS op +38=10 (enable) line +42=1 type +7=02'
check "the enable is good                   " 'complete: status +39=10 (good), code 0 - line 1 enabled as secondary station'
check "STATUS SUBSYS lists APPCSUBS         " "console: PUT 5,1 'APPCSUBS'"
check "the subsystem is enabled             " "console: PUT 5,36 'Enabled       '"
check "and not communicating                " "console: PUT 5,53 'N'"
# The station address is the line open's PL+24 (read by the SDLC line code at the line open),
# the configured local station address 01; SSP's enable leaves +12 at 00.
check "the line open carries the station     " 'station +24=01'
check "comm shows the line waiting          " 'line1: open, enabled, secondary station 01 awaiting contact'
# DISABLE terminates and detaches the line; the detach runs #CARW again,
# in its release form (the SNA quiesce action), which frees the descriptor.  The
# second ENABLE then opens the line again: without the release #CARW
# refuses it (+3 = 80) and SSP says SYS-1916 DLC open failure 43.
check "DISABLE detaches the line            " 'IS op +38=20 (terminate and detach) line +42=1'
check "the detach releases the descriptor   " '#CARW releases line descriptor'
check "#CARW frees it                       " '#CARW released the line descriptor, +3=50'
opens=$(echo "$out" | grep -c '#CARW returned +3=30, line descriptor' || true)
if [ "$opens" -eq 2 ]; then
  echo "  a second ENABLE opens the line again  PASS"; pass=$((pass + 1))
else
  echo "  a second ENABLE opens the line again  FAIL ($opens good opens)"; fail=$((fail + 1))
fi
if echo "$out" | grep -q 'SYS-1916'; then
  echo "  no DLC open failure                   FAIL"; fail=$((fail + 1))
else
  echo "  no DLC open failure                   PASS"; pass=$((pass + 1))
fi

# The same ENABLE over the snusnu QA concentrator: the link connects when
# SSP opens the line.
snusnu=${SNUSNU_DIR:-$PWD/../snusnu}
port=${SNUSNU_QA_PORT:-18082}
built=
if [ -n "${SNUSNU_QA_CONCENTRATOR:-}" ] && [ -x "$SNUSNU_QA_CONCENTRATOR" ]; then
  cp "$SNUSNU_QA_CONCENTRATOR" "$TMP/qa" && built=1
elif command -v go >/dev/null 2>&1 && [ -d "$snusnu/concentrator/cmd/snusnu-concentrator-qa" ]; then
  if (cd "$snusnu/concentrator" && go build -o "$TMP/qa" ./cmd/snusnu-concentrator-qa) >"$TMP/build.log" 2>&1; then
    built=1
  else
    echo "  (the QA concentrator did not build: $(tail -1 "$TMP/build.log"); SNUSNU_QA_CONCENTRATOR can name a built one)"
  fi
fi
if [ -n "$built" ]; then
  (cd "$TMP" && export TMPDIR="$TMP" && exec "$TMP/qa" -listen "127.0.0.1:$port" -origin "http://localhost:$port") \
      >"$TMP/qa.log" 2>&1 &
  qa=$!
  trap 'kill $qa 2>/dev/null; wait $qa 2>/dev/null; rm -rf "$TMP"' EXIT
  for _ in $(seq 1 100); do
    grep -q "QA database" "$TMP/qa.log" 2>/dev/null && break
    sleep 0.1
  done
  umask 077
  # The published QA fixture token, passed through a file.
  printf '%s\n' "qa-alice-router-token-1234567890" >"$TMP/alice.token"
  out=$(run_enable "set line1 snusnu ws://127.0.0.1:$port/router/v1/ws
set line1 snusnu-token file:$TMP/alice.token
set line1 snusnu-cp QAALICE.SIM36")
  [ -n "$VERBOSE" ] && echo "$out"
  # The port is fixed, so the concentrator must be this run's own: another
  # one on the port (a second run of this gate outside a private network
  # namespace) makes ours exit, and both guests then sign on as QAALICE to
  # the survivor, which drops one of them (close 4002, replaced by a newer
  # connection).
  if kill -0 "$qa" 2>/dev/null; then
    echo "  the QA concentrator is this run's     PASS"; pass=$((pass + 1))
  else
    echo "  the QA concentrator is this run's     FAIL ($(tail -1 "$TMP/qa.log"))"; fail=$((fail + 1))
  fi
  check "the line is carried by snusnu        " 'line1: SDLC line opened by the system (2609 CMN01), carried by line1 snusnu'
  check "the link comes up                    " 'line1: link up (line1 snusnu)'
  check "comm shows the link ready             " 'line1 snusnu: ready'
  if echo "$out" | grep -q "qa-alice-router-token"; then
    echo "  the token never appears FAIL"; fail=$((fail + 1))
  else
    echo "  the token never appears PASS"; pass=$((pass + 1))
  fi
else
  echo "  (no QA concentrator: the snusnu part is skipped)"
fi

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
