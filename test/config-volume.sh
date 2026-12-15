#!/bin/sh
# Configuration inspection with a user-supplied volume: the attach report,
# `show config` across every disk0 mode, and `save config stdout` replaying
# the media state, including a diskette and a tape folder.  Asserts SIM/36's
# own report lines; nothing read from the volume is recorded here beyond the
# entry counts the attach report prints.
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

volname=$(basename "$SIM36_VOLUME")
mkdir -p "$TMP/tapes"
cat > "$TMP/run.sim" <<EOS
do $ROOT/test/advanced36-nolisten.sim
attach disk0 "$SIM36_VOLUME" overlay
set station 0.1 signon-at-ipl on
show config
save config stdout
attach disk0 "$SIM36_VOLUME" ro
show config
attach disk0 "$SIM36_VOLUME" rw
show config
detach disk0
show config
attach diskette0 "$SIM36_VOLUME" rw
attach tape0 "$TMP/tapes" ro
show config
save config stdout
detach diskette0
detach tape0
save config stdout
quit
EOS

rc=0
out=$("$SIM36" -c "$TMP/run.sim" 2>&1) || rc=$?
[ -n "${VERBOSE:-}" ] && echo "$out"

# The n-th "  <device>  ..." line of the `show config` media blocks.
media() {   # media <device> <n>
  printf '%s\n' "$out" | awk -v d="  $1 " -v n="$2" 'index($0, d) == 1 && ++c == n { print; exit }'
}
endswith() {   # endswith <name> <text> <suffix>
  case "$2" in
    *"$3") echo "  $1 PASS"; pass=$((pass + 1)) ;;
    *) echo "  $1 FAIL  (line '$2' does not end in '$3')"; fail=$((fail + 1)) ;;
  esac
}

check "attach reports the volume and its VTOC  " "volume $volname: "
check "attach reports VTOC entry counts         " " system and "
endswith "show config: disk0 overlay              " "$(media disk0 1)" "  overlay"
endswith "show config: disk0 readonly             " "$(media disk0 2)" "  readonly"
endswith "show config: disk0 writable             " "$(media disk0 3)" "  writable"
endswith "show config: detached disk0             " "$(media disk0 4)" "(none)  writable"
endswith "show config: diskette0 writable         " "$(media diskette0 5)" "  writable"
endswith "show config: tape0 readonly             " "$(media tape0 5)" "  readonly"
check "save config replays the overlay attach   " "attach disk0 "
check "save config: overlay mode last           " "$volname overlay"
check "save config replays the diskette attach  " "$volname rw"
check "save config replays the tape folder      " "tapes ro"
check "save config: detached disk0 mode         " "set disk0 writable"
check "save config: detached diskette0 mode     " "set diskette0 writable"
check "save config: detached tape0 mode         " "set tape0 readonly"
check "save config: the station definition      " "set station 0.1 signon-at-ipl on"
if [ "$rc" -eq 0 ]; then echo "  the file runs to its quit             PASS"; pass=$((pass + 1))
else echo "  the file runs to its quit             FAIL  (exit $rc)"; fail=$((fail + 1)); fi

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
