#!/bin/sh
# Configuration inspection with a user-supplied volume: the attach report,
# `show config` across every disk0 mode, and `save config stdout` replaying
# the media state, including a diskette and a tape folder.  The saved file is
# then loaded into a fresh session, which must come back with the same media
# and modes.  Asserts SIM/36's own report lines; nothing read from the volume
# is recorded here beyond the entry counts the attach report prints.
#
# `save config` writes absolute host paths and quotes any that need it: on
# Windows every path holds backslashes, and the tape folder's name holds a
# space so the quoting is exercised on every host.  The saved lines are
# therefore checked after undoing that quoting (see unquoted below).
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

volname=$(basename "$SIM36_VOLUME")
mkdir -p "$TMP/tape folder"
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
attach tape0 "$TMP/tape folder" ro
show config
save config stdout
attach disk0 "$SIM36_VOLUME" overlay
save config "$TMP/saved.sim"
attach disk0 "$SIM36_VOLUME" rw
detach disk0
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
# The `attach` lines of the transcript with the save quoting undone and the
# host path separator made '/': "C:\\a\\b c" overlay -> C:/a/b c overlay.
unquoted=$(printf '%s\n' "$out" | grep '^attach ' | sed 's/\\\\/\//g; s/"//g')
checkline() {   # checkline <name> <fixed-string pattern> <text>
  if printf '%s\n' "$3" | grep -qF -- "$2"; then
    echo "  $1 PASS"; pass=$((pass + 1))
  else
    echo "  $1 FAIL  (looked for: $2)"; fail=$((fail + 1))
  fi
}
checkline "save config replays the overlay attach   " "attach disk0 " "$unquoted"
checkline "save config: overlay mode last           " "/$volname overlay" "$unquoted"
checkline "save config replays the diskette attach  " "attach diskette0 " "$unquoted"
checkline "save config: diskette0 path and mode     " "/$volname rw" "$unquoted"
checkline "save config replays the tape folder      " "/tape folder ro" "$unquoted"
# Writable is the default mode of an empty drive, so the last save, with
# everything detached, says nothing about disk0 or diskette0.
absent() {   # absent <name> <fixed-string pattern>
  if printf '%s\n' "$out" | grep -qF -- "$2"; then
    echo "  $1 FAIL  (found: $2)"; fail=$((fail + 1))
  else
    echo "  $1 PASS"; pass=$((pass + 1))
  fi
}
absent "save config: default disk0 mode omitted " "set disk0 "
absent "save config: default diskette0 omitted  " "set diskette0 "
check "save config: detached tape0 mode         " "set tape0 readonly"
check "save config: the station definition      " "set station 0.1 signon-at-ipl on"
if [ "$rc" -eq 0 ]; then echo "  the file runs to its quit             PASS"; pass=$((pass + 1))
else echo "  the file runs to its quit             FAIL  (exit $rc)"; fail=$((fail + 1)); fi

# Load the saved file into a fresh session: the paths must parse back to the
# same media, whatever quoting and separators the host gave them.
printf 'do "%s"\nshow config\nquit\n' "$TMP/saved.sim" > "$TMP/reload.sim"
rrc=0
reload=$("$SIM36" -c "$TMP/reload.sim" 2>&1) || rrc=$?
[ -n "${VERBOSE:-}" ] && echo "$reload"
reloaded() {   # reloaded <device>: its `show config` line, separators made '/'
  printf '%s\n' "$reload" | grep "^  $1 " | tr '\\' '/'
}
endswith "reload: disk0 volume and overlay        " "$(reloaded disk0)" "/$volname  overlay"
endswith "reload: diskette0 volume and writable   " "$(reloaded diskette0)" "/$volname  writable"
endswith "reload: tape0 folder and readonly       " "$(reloaded tape0)" "/tape folder  readonly"
if [ "$rrc" -eq 0 ]; then echo "  the saved file loads to its quit       PASS"; pass=$((pass + 1))
else echo "  the saved file loads to its quit       FAIL  (exit $rrc)"; fail=$((fail + 1)); fi

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
