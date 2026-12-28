#!/bin/sh
# The disk layer over a user-supplied volume: `show storage`, both VTOCs, a
# library directory, the boot record, raw sectors at both ends of the volume,
# a member load, `dump`, `show cpu`, `reset`, and the refusals for malformed
# or out-of-range operands.  Asserts SIM/36's own report lines; the volume's
# contents are never recorded here.
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

prelude="do $ROOT/test/advanced36-nolisten.sim
attach disk0 \"$SIM36_VOLUME\" overlay
ipl pause"

# The member to load is the volume's own: the first load module the #RPGLIB
# listing shows, with the size and link address that listing gives.  Every
# SSP release has #RPGLIB, but which members it holds, and their sizes,
# differ between releases.
printf '%s\nshow lib #RPGLIB 5\nquit\n' "$prelude" > "$TMP/lib.sim"
listing=$("$SIM36" -c "$TMP/lib.sim" 2>&1) || true
member=$(echo "$listing" | sed -n 's/^  O \([^ ]*\) *sector [0-9]* *\([0-9]*\) sectors *link \([0-9A-F]*\) .*/\1 \2 \3/p' | head -1)
set -- $member
if [ $# -ne 3 ]; then
  echo "  #RPGLIB lists a load module            FAIL  (no 'O' member in the first five)"
  echo "0 passed, 1 failed"
  exit 1
fi
name=$1; sectors=$2; link=$3
dumpat=$(echo "$link" | tr 'A-F' 'a-f')

cat > "$TMP/run.sim" <<EOS
$prelude
show storage
vtoc system
vtoc user
show lib #RPGLIB 5
show lib NOSUCH
boot
show disk0 sector 8191 1
set iar 1000
set xr1 0800
set xr2 ffff
set pxr1 80
set psr 03
set wr6 0029
show cpu
load member #RPGLIB $name
dump $link 10
load member #RPGLIB NOSUCH
load member NOSUCH X
show status
reset --yes
show status
quit
EOS

rc=0
out=$("$SIM36" -c "$TMP/run.sim" 2>&1) || rc=$?
[ -n "${VERBOSE:-}" ] && echo "$out"
check "show storage: 8 MB of main storage      " 'main storage 8192 KB (8388608 bytes)'
check "show storage: the volume geometry      " ' sectors, '
check "vtoc system: the system-area VTOC      " '-- system-area VTOC (block '
check "vtoc system: the #LIBRARY extent       " '  LIBRARY   Library '
check "vtoc user: the user VTOC               " '-- user VTOC (block '
check "lib: directory header                  " '#RPGLIB: extent '
check "lib: a member line                     " "  O $name "
check "lib: unknown library                   " 'no such entry'
check "boot: the boot record                  " 'boot record at sector 8191:'
check "boot: the #LIBRARY extent              " '#LIBRARY extent '
check "sector: the boot sector                " '-- sector 8191 --'
check "set/show cpu: registers                " 'IAR 1000  ARR 0000  XR1 0800  XR2 FFFF  PSR '
check "set/show cpu: PXR1                     " 'xr1 80  xr2 00'
check "set/show cpu: work register 6          " 'WR6 0029'
check "load: a member at its link address     " "loaded $name ($sectors sectors) at $link; IAR set"
check "dump: one line at the link address     " "00$dumpat  "
check "load: unknown member                   " 'no member NOSUCH in #RPGLIB'
check "load: unknown library                  " 'no such library'
check "reset: the machine is released         " 'reset complete; machine stopped and configuration editable'
check "show status after reset                " 'machine configurable (not constructed)'
if [ "$rc" -eq 0 ]; then echo "  the file runs to its quit             PASS"; pass=$((pass + 1))
else echo "  the file runs to its quit             FAIL  (exit $rc)"; fail=$((fail + 1)); fi

# Each of these stops its command file with an error, so each runs alone.
refused() {   # refused <name> <command> <fixed-string message>
  printf '%s\n%s\nquit\n' "$prelude" "$2" > "$TMP/err.sim"
  out=$("$SIM36" -c "$TMP/err.sim" 2>&1) || true
  check "$1" "$3"
}
refused "sector past the end of the volume       " "show disk0 sector 999999999" 'outside the volume'
refused "dump past the end of main storage       " "dump ffff00 200" 'guest access FFFF00+512 outside 1000000 bytes of main storage'
refused "sector with a non-numeric operand       " "show disk0 sector x" "'x' is not a decimal number"
refused "definition is latched by the IPL        " "set machine task-work-area 61" \
    "machine definition is latched by the current IPL; use 'reset' before changing it"
refused "attach while latched                    " "attach disk0 \"$SIM36_VOLUME\" ro" \
    "machine definition is latched by the current IPL"
refused "load without operands                   " "load member" 'load member <library> <member>'

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
