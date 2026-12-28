#!/bin/sh
# An IPL with bus 0 given to TWX1: its default stations neither listen nor
# say that they do not, and the console named is the TWX1 endpoint.
#
# SIM36                  the sim36 executable (default: build/linux/sim36)
# SIM36_FIRMWARE_5362    the 5362 IPL ROS (8264791.bin); skipped without it
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
SIM36=${SIM36:-$here/build/linux/sim36}
if [ ! -f "${SIM36_FIRMWARE_5362:-}" ]; then
    echo "SKIP: set SIM36_FIRMWARE_5362 to the 5362 IPL ROS (8264791.bin)"
    exit 77
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/sim36-twx1-ipl.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM
fail=0

for multiplex in on off; do
    cat >"$work/run.sim" <<EOF
set terminal multiplex listen 127.0.0.1:2597
set terminal twx1 0 listen 127.0.0.1:2593
set terminal multiplex $multiplex
set machine model 5362
set machine csp-type microcode
set firmware 5362 "$SIM36_FIRMWARE_5362"
create disk0 "$work/blank-$multiplex.img" 60M
ipl pause
show terminal
quit
EOF
    out=$(cd "$work" && "$SIM36" -s run.sim 2>&1 </dev/null) || { echo "  FAIL  multiplex $multiplex: sim36 failed"; fail=1; }
    bad=$fail
    printf '%s\n' "$out" | grep -qF "console twx1 127.0.0.1:2593" ||
        { echo "  FAIL  multiplex $multiplex: the IPL line does not name the TWX1 console"; bad=1; }
    if printf '%s\n' "$out" | grep -qE 'per-station listener disabled|127\.0\.0\.1:230[2-6]|^  0\.[0-9] .*available$'; then
        echo "  FAIL  multiplex $multiplex: a station on the TWX1 bus is reported or listens"; bad=1
    fi
    if [ "$bad" -ne 0 ]; then printf '%s\n' "$out"; fail=1
    else echo "  PASS  multiplex $multiplex"; fi
done
exit $fail
