#!/bin/sh
# docs/hardware-csp.md section 20: the monitor displays and alters main storage
# and disk storage on a running SSP system, the generic capability behind the
# 5362 panel's Console Alter/Display (function 7).  The volume is attached with
# an overlay, so the image on disk is never changed.
#
# Uses the shared volume harness (test/gate-common.sh): SIM36_VOLUME, or a
# volume autoinstall builds (SIM36_GATE_RELEASES + SIM36_AUTOINSTALL_VOLUMES),
# or the licensed SSP volume.  Without one the gate is skipped (77).
#
# The checks: alter a disk sector and read it back, alter a word of main
# storage and read it back, and confirm the tools list the running system's
# files.  No value from the volume is stored in the repository.
set -u
here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$here"
. test/gate-common.sh

cat > "$TMP/run.sim" <<EOS
set terminal multiplex off
attach disk0 $SIM36_VOLUME overlay
ipl pause
step 2000000
vtoc system
show disk0 sector 8 1
write disk0 sector 8 0 DE AD BE EF
show disk0 sector 8 1
poke 1000 5A A5 C3
dump 1000 3
quit
EOS
out=$("$SIM36" -c "$TMP/run.sim" < /dev/null 2>&1)

# Disk storage: the alter wrote the sector, and a re-display shows it.
check "disk sector altered"     "wrote 4 bytes at sector 8 offset 0"
check "disk sector reads back"  "de ad be ef"
# Main storage: poke wrote it, and dump shows it.
check "main storage altered"    "5a a5 c3"
# The tools navigate the running system's files.
check "vtoc lists the library"  "LIBRARY"

echo "alter/display recovery: $pass passed, $fail failed"
[ "$fail" -eq 0 ] || exit 1
