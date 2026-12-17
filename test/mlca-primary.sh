#!/bin/sh
# A System/36 as the SDLC primary over snusnu: SSP 5.1 to the QA
# concentrator's SNUSNU.PING.  `autoinstall r5.1` builds a 5364; a 5360 disk
# made by an older r5.1 (8-inch SSP 5.1) works the same way.
#
# The autoinstalled SSP 5.1 system (autoinstall r5.1) configures line 1 as a
# primary nonswitched SDLC line, remote system SVC at station 01, and the APPC
# subsystem APPCSUBS with remote location PING.  SSP's #SDLC starts MLCA
# autopoll (8800) over its poll list and sends only when the adapter ends it:
# the model walks the list, hands the queued XID and SNRM back to SSP, and
# plays the secondary station at the far end of the line.  The gate checks
# that ENABLE reaches the XID exchange and normal response mode, that STRTGRP
# PING starts the session group (BIND, CNOS, the user session BIND carried as
# I-frames).  APING itself is not run: SSP 5.1 answers a mapped evoke with
# return code 80C1 ("mapped conversation not allowed") because SSP-ICF base,
# which carries the mapped-conversation overlay $IRMAP, is not installed and
# no bitsavers 5.1 set has it.
#
# SIM36_MLCA_PRIMARY_VOLUME  a disk made by `autoinstall r5.1` (attached as an
#                    overlay; nothing reaches the image); unset -> one is
#                    installed from SIM36_AUTOINSTALL_MEDIA (about 10 minutes)
# SIM36_AUTOINSTALL_MEDIA  the bitsavers files (see autoinstall-offline.sh)
# SNUSNU_QA_CONCENTRATOR / SNUSNU_DIR  a built QA concentrator, or a snusnu
#                    checkout and Go to build one; neither -> skipped.  The
#                    concentrator must take a System/36's back-level LEN XID3
#                    (snusnu a786c49, #18, or later); an older one resets the
#                    circuit at the first XID and the gate says so.
# SNUSNU_QA_PORT     its listen port (default: a free port the gate picks)
#
# Without a volume (or media) or a concentrator the gate is skipped.
set -u
cd "$(dirname "$0")/.."
SIM36=${SIM36:-build/linux-make/sim36}
if [ ! -x "$SIM36" ]; then
  echo "SKIP: no sim36 executable at $SIM36 (set SIM36)"
  exit 77
fi
VOLUME=${SIM36_MLCA_PRIMARY_VOLUME:-}
MEDIA=${SIM36_AUTOINSTALL_MEDIA:-}
if [ -z "$VOLUME" ] && { [ -z "$MEDIA" ] || [ ! -d "$MEDIA" ]; }; then
  echo "SKIP: set SIM36_MLCA_PRIMARY_VOLUME to an 'autoinstall r5.1' disk, or SIM36_AUTOINSTALL_MEDIA to the media"
  exit 77
fi
TMP=$(mktemp -d)
qa=
trap '[ -n "$qa" ] && kill $qa 2>/dev/null; wait $qa 2>/dev/null; rm -rf "$TMP"' EXIT
pass=0; fail=0
check() {   # check <name> <fixed-string pattern>
  if echo "$out" | grep -qF -- "$2"; then
    echo "  $1 PASS"; pass=$((pass + 1))
  else
    echo "  $1 FAIL  (looked for: $2)"; fail=$((fail + 1))
  fi
}

snusnu=${SNUSNU_DIR:-$PWD/../snusnu}
py=${PYTHON:-python3}
free_port() {
  "$py" -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'
}
# Exit 0 once something accepts on 127.0.0.1:<port>.
accepts() {
  "$py" -c 'import socket, sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 0.5).close()' "$1" 2>/dev/null
}
# Our concentrator is running.  An exited one stays a zombie that kill -0
# still finds, so its log is read too: a failed listen is logged there.
qa_alive() {
  kill -0 $qa 2>/dev/null && ! grep -q 'listen tcp' "$TMP/qa.log"
}
if [ -n "${SNUSNU_QA_CONCENTRATOR:-}" ] && [ -x "$SNUSNU_QA_CONCENTRATOR" ]; then
  cp "$SNUSNU_QA_CONCENTRATOR" "$TMP/qa"
elif command -v go >/dev/null 2>&1 && [ -d "$snusnu/concentrator/cmd/snusnu-concentrator-qa" ] &&
     (cd "$snusnu/concentrator" && go build -o "$TMP/qa" ./cmd/snusnu-concentrator-qa) >"$TMP/build.log" 2>&1; then
  :
else
  echo "SKIP: no QA concentrator (set SNUSNU_QA_CONCENTRATOR, or SNUSNU_DIR with Go installed)"
  exit 77
fi

if [ -z "$VOLUME" ]; then
  mkdir -p "$TMP/cache/downloads"
  find "$MEDIA" -maxdepth 4 -type f \( -name '*.zip' -o -name '*.IMD' \) | while read -r f; do
    name=$(basename "$f")
    [ -e "$TMP/cache/downloads/$name" ] || ln -s "$f" "$TMP/cache/downloads/$name" 2>/dev/null ||
        cp "$f" "$TMP/cache/downloads/$name"
  done
  VOLUME=$TMP/r51.img
  echo "set terminal multiplex off" > "$TMP/start.sim"
  cat > "$TMP/install.sim" <<SIM
set autoinstall cache $TMP/cache
create disk0 $VOLUME 200M
autoinstall r5.1 --offline --yes
quit
SIM
  "$SIM36" -c "$TMP/start.sim" -s "$TMP/install.sim" > "$TMP/install.txt" 2>&1
  if ! grep -q "^autoinstall: done: " "$TMP/install.txt"; then
    grep "^autoinstall:" "$TMP/install.txt" | tail -5
    echo "FAIL: autoinstall r5.1 did not finish"
    exit 1
  fi
fi

# Start the concentrator; it is ours once it is alive and its port accepts.
# Without a network namespace (the suite gives the gate one on Linux) another
# gate's concentrator may hold a fixed port: this one would then fail to bind
# while the guest logs in to the other.  A port taken between free_port and
# the bind makes it exit: take another.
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
  kill $qa 2>/dev/null; wait $qa 2>/dev/null
  qa=
  [ -n "${SNUSNU_QA_PORT:-}" ] && break
done
if [ -z "$qa" ]; then
  cat "$TMP/qa.log"
  echo "FAIL: the QA concentrator does not listen on 127.0.0.1:$port"
  exit 1
fi
umask 077
# The published QA fixture token, passed through a file.
printf '%s\n' "qa-alice-router-token-1234567890" >"$TMP/alice.token"

cat > "$TMP/run.sim" <<EOS
set terminal multiplex off
set machine ipl-type attend
attach disk0 $VOLUME overlay
set line1 snusnu ws://127.0.0.1:$port/router/v1/ws
set line1 snusnu-token file:$TMP/alice.token
set line1 snusnu-cp QAALICE.SIM36
set line1 snusnu-partner SNUSNU.PING
ipl
wait idle 120
console put 6 56 QSECOFR
console put 16 56 121726
console put 18 56 120000
console send Enter
wait idle 120
console send Enter
wait idle 120
trace comm
console clear
console put 22 3 ENABLE APPCSUBS,#CNFGLIB,1
console send Enter
wait idle 120
wait 15
console clear
console put 22 3 STRTGRP PING
console send Enter
wait idle 120
wait 15
trace off
console clear
console put 22 3 STATUS APPC,PING
console send Enter
wait idle 120
console show
console send Cmd7
wait idle 60
comm
quit
EOS
"$SIM36" -c "$TMP/run.sim" >"$TMP/sim.log" 2>&1
out=$(cat "$TMP/sim.log"); [ -n "${KEEP:-}" ] && cp "$TMP/sim.log" "$KEEP"
[ -n "${VERBOSE:-}" ] && echo "$out" | grep -v "^comm  SVC 44 iob=.*8700\|receive IOB queued"
if grep -q "APPN XID3 activation failed" "$TMP/qa.log"; then
  echo "  (the QA concentrator reset the circuit at the System/36's XID3: it predates snusnu a786c49,"
  echo "   which takes back-level LEN nodes; rebuild it, or unset SNUSNU_QA_CONCENTRATOR to build from SNUSNU_DIR)"
fi
if echo "$out" | grep -qF "SYS-7914"; then
  echo "  (ENABLE answered SYS-7914: the SETCOMM line type was lost; docs/autoinstall.md, 'SETCOMM 1,NONSWTCH')"
fi
check "#SDIT enables line 1 as the primary     " 'line 1 enabled as SDLC primary station FF'
check "the line is carried by snusnu          " 'carried by line1 snusnu'
check "#SDLC starts autopoll on its poll list   " 'start autopoll (RR) active on line 1, poll list at'
check "the queued XID ends autopoll            " 'autopoll ended: station 01'
check "the XID goes to the link                 " 'line 1: guest -> station 01: XID P/F'
check "SNUSNU.PING's XID comes back             " "line 1: -> guest XID P/F"
check "SNRM is answered UA                      " 'line 1: -> guest UA P/F (UA: the circuit is open'
check "the BIND goes out as an I-frame          " 'line 1: guest -> station 01: I N(S)=0 N(R)=0'
check "the partner's answers come as I-frames   " 'line 1: -> guest I N(S)=0 N(R)=1'
check "STATUS APPC lists the group *BLANK        " "console: PUT 7,1 '*BLANK  '"
check "the session group is started             " "console: PUT 7,11 'Started    '"
check "with one active local session            " "console: PUT 7,64 '001'"
check "no command is left unmodelled            " "MLCA, open, enabled, primary station FF"
if echo "$out" | grep -qF "is not modelled"; then
  echo "  a command was not modelled FAIL"; fail=$((fail + 1))
fi
if echo "$out" | grep -q "router-token"; then
  echo "  the token never appears FAIL"; fail=$((fail + 1))
else
  echo "  the token never appears PASS"; pass=$((pass + 1))
fi
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
