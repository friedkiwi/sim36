#!/bin/sh
# ENABLE of an APPC subsystem on a 5360, or with SIM36_MLCA_MODEL=5364 on a
# 5364: the MLCA form of SVC 44.  SSP 5.1 (5727-SS6) for the 5363/5364
# carries the same line modules as R5.1 and issues the same requests.
#
# On the 8-inch releases SSP's line task #SDIT drives the multiline
# communications adapter itself: it enables the line with an IS block whose
# MLCA command is 80C0, then #SDIT and #SDLC queue receive IOBs (8300, then
# 8700s) that wait for a primary.  With nothing connected the enable
# completes (a nonswitched modem has DSR) and the receives are held;
# STATUS SUBSYS shows APPCSUBS "Enabled", not communicating, and DISABLE
# turns the line off again (8080).
# With the snusnu QA concentrator running (SNUSNU_DIR names a snusnu checkout
# and Go is installed), a second run attaches line 1 to it, and
# sim36_snusnu_probe (SIM36_SNUSNU_PROBE) calls the System/36: the partner's
# XID reaches #SDLC, its XID3 answer goes back over the link, and the
# guest takes the SNRM the model sends when the partner's link is ready.
# The probe presents itself as the remote system the configuration names
# (REMSYS: block 05D, XID 05D02): #SDLC answers each XID at once with the
# XID it holds, and #IANJ judges the partner's XID3 afterwards.  For any
# other partner it rejects the XID3 (an XID negotiation error, CV X'22', in
# the next answer), and #SDLC then takes no SNRM and #SDIT disables the line.
# Whether the SNRM came before or after that verdict would then decide the
# gate.  The probe is no APPC partner beyond the link, so the gate checks
# the link level only.
#
# SIM36_MLCA_MODEL   the machine model (default 5360); 5364 takes its volume
#                    from SIM36_MLCA_5364_VOLUME instead, an SSP 5.1
#                    (5727-SS6) volume configured the same way, with line 1
#                    set by SETCOMM 1,NONSWTCH
# SIM36_MLCA_VOLUME  an SSP R3, R5 or R5.1 volume (5360) with base and extended
#                    communications installed and, in #CNFGLIB, an APPC
#                    subsystem member APPCSUBS on a nonswitched SDLC line
#                    member (CNFIGICF; docs/snusnu-link.md says how);
#                    unset -> the gate is skipped
# SNUSNU_DIR         snusnu checkout for the QA concentrator (optional)
# SNUSNU_QA_CONCENTRATOR  a QA concentrator already built from it, for a
#                    sandbox where Go cannot run (optional)
# SNUSNU_QA_PORT     its listen port (default 18083)
#
# The volume is attached as an overlay, so nothing reaches the image.  The
# console is driven from the monitor; no 5250 listener is opened.
set -e
cd "$(dirname "$0")/.."
model=${SIM36_MLCA_MODEL:-5360}
case $model in
  5360) ;;
  5364) SIM36_MLCA_VOLUME=${SIM36_MLCA_5364_VOLUME:-} ;;
  *) echo "SIM36_MLCA_MODEL must be 5360 or 5364, not $model"; exit 1 ;;
esac
if [ -z "${SIM36_MLCA_VOLUME:-}" ]; then
  [ "$model" = 5364 ] && echo "SKIP: no 5364 communications volume (set SIM36_MLCA_5364_VOLUME)" ||
    echo "SKIP: no 5360 communications volume (set SIM36_MLCA_VOLUME)"
  exit 77
fi
SIM36_VOLUME=$SIM36_MLCA_VOLUME
. test/gate-common.sh

script() {   # script <extra monitor lines> <monitor lines after ENABLE>
cat <<EOS
set terminal multiplex off
set machine model $model
set machine ipl-type attend
attach disk0 $SIM36_VOLUME overlay
$1
ipl
wait idle 120
put console 6 56 QSECOFR
put console 16 56 010196
put console 18 56 120000
send console Enter
wait idle 120
send console Enter
wait idle 120
trace comm
clear console
put console 22 3 ENABLE APPCSUBS,#CNFGLIB,1
send console Enter
wait idle 120
wait 5
$2
EOS
}

cat > "$TMP/run.sim" <<EOS
$(script "" "trace off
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
show comm")
quit
EOS
out=$("$SIM36" -c "$TMP/run.sim" 2>&1)
[ -n "$VERBOSE" ] && echo "$out"
check "the machine is a $model                 " "IPL started: $model"
check "its lines are the MLCA model         " "MLCA"
check "#SDIT enables the line: 80C0          " 'MLCA 80C0 (control) line 1 (+18=16) protocol 02 station 01'
check "the enable completes 40               " 'MLCA complete: 40, status 0 00 - line 1 enabled as SDLC secondary station 01'
check "the console says so                   " 'line1: SDLC line enabled by the system (MLCA, secondary station 01), nothing connected'
check "#SDIT queues a receive initial        " 'MLCA 8300 (receive initial) line 1'
check "#SDLC queues receive delayed IOBs     " 'MLCA 8700 (receive delayed) line 1'
check "the receives wait                     " 'receive IOB queued on line 1 (9 receives held)'
check "STATUS SUBSYS lists APPCSUBS          " "console: PUT 5,1 'APPCSUBS'"
check "the subsystem is enabled              " "console: PUT 5,36 'Enabled       '"
check "and not communicating                 " "console: PUT 5,53 'N'"
check "comm shows the line enabled           " 'line1: MLCA, open, enabled, secondary station 01, 9 receive IOBs held'
check "DISABLE turns the line off: 8080      " 'MLCA 8080 (control) line 1'
check "the held IOBs go without a post       " 'line 1 disabled: DTR off; 9 queued IOBs dropped without a post'
check "comm shows the line off               " 'line1: MLCA, not open, not enabled'
if echo "$out" | grep -qE "is not (modelled|implemented)"; then
  echo "  no command is left unmodelled FAIL"; fail=$((fail + 1))
else
  echo "  no command is left unmodelled PASS"; pass=$((pass + 1))
fi

# The same ENABLE over the snusnu QA concentrator, and a call from the probe.
snusnu=${SNUSNU_DIR:-$PWD/../snusnu}
port=${SNUSNU_QA_PORT:-18083}
probe=${SIM36_SNUSNU_PROBE:-}
built=
if [ -n "${SNUSNU_QA_CONCENTRATOR:-}" ] && [ -x "$SNUSNU_QA_CONCENTRATOR" ]; then
  cp "$SNUSNU_QA_CONCENTRATOR" "$TMP/qa" && built=1
elif command -v go >/dev/null 2>&1 && [ -d "$snusnu/concentrator/cmd/snusnu-concentrator-qa" ] &&
     (cd "$snusnu/concentrator" && go build -o "$TMP/qa" ./cmd/snusnu-concentrator-qa) >"$TMP/build.log" 2>&1; then
  built=1
fi
if [ -n "$built" ] && [ -n "$probe" ] && [ -x "$probe" ]; then
  (cd "$TMP" && export TMPDIR="$TMP" && exec "$TMP/qa" -listen "127.0.0.1:$port" -origin "http://localhost:$port") \
      >"$TMP/qa.log" 2>&1 &
  qa=$!
  trap 'kill $qa 2>/dev/null; wait $qa 2>/dev/null; rm -rf "$TMP"' EXIT
  for _ in $(seq 1 100); do
    grep -q "QA database" "$TMP/qa.log" 2>/dev/null && break
    sleep 0.1
  done
  umask 077
  # The published QA fixture tokens, passed through files.
  printf '%s\n' "qa-bob-router-token-1234567890" >"$TMP/bob.token"
  printf '%s\n' "qa-alice-router-token-1234567890" >"$TMP/alice.token"
  # The machine waits for the probe's call: the monitor's wait ends when the
  # probe's file appears.
  cat > "$TMP/run.sim" <<EOS
$(script "set line1 snusnu ws://127.0.0.1:$port/router/v1/ws
set line1 snusnu-token file:$TMP/bob.token
set line1 snusnu-cp QABOB.S36" "show comm
wait 60
trace off
show comm")
quit
EOS
  "$SIM36" -c "$TMP/run.sim" >"$TMP/sim.log" 2>&1 &
  sim=$!
  for _ in $(seq 1 600); do
    grep -q "link up (line1 snusnu)" "$TMP/sim.log" 2>/dev/null && grep -q "comm.*9 receives held" "$TMP/sim.log" && break
    sleep 0.2
  done
  "$probe" --url "ws://127.0.0.1:$port/router/v1/ws" --token "file:$TMP/alice.token" --cp QAALICE.REMSYS \
      --node 05D05D02 --partner QABOB.S36 >"$TMP/probe.log" 2>&1 || true
  wait $sim || true
  out=$(cat "$TMP/sim.log" "$TMP/probe.log")
  [ -n "$VERBOSE" ] && echo "$out"
  check "the line is carried by snusnu         " 'line1: SDLC line enabled by the system (MLCA, secondary station 01), carried by line1 snusnu'
  check "the link comes up                     " 'line1: link up (line1 snusnu)'
  check "the probe's call connects             " 'line1: call connected to router'
  check "the partner's XID goes to #SDLC       " 'line 1: -> guest XID P/F, 0 bytes (the partner'"'"'s XID)'
  check "#SDLC answers with its XID            " 'line 1: guest -> XID P/F,'
  check "which goes to the link                " 'bytes sent to the link'
  check "the partner's link ready is an SNRM   " "line 1: -> guest SNRM P/F (the partner's link is ready)"
  check "#SDLC answers UA                      " 'the guest accepted SNRM: normal response mode, link ready sent to the partner'
  check "the probe sees the link ready         " 'probe: partner link ready'
  check "#SDLC acknowledges the partner's I-frame" 'line 1: guest -> RR N(R)=1'
  if echo "$out" | grep -q "router-token"; then
    echo "  the token never appears FAIL"; fail=$((fail + 1))
  else
    echo "  the token never appears PASS"; pass=$((pass + 1))
  fi
else
  echo "  (no Go, snusnu checkout or probe: the QA concentrator part is skipped)"
fi

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
