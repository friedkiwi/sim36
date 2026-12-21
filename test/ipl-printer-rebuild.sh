#!/bin/sh
# IPL the shipped printer topology (console 0.0, printer 0.1, displays
# 0.2..0.6) through SSP's IPL-time file rebuild and printer discovery: W3
# reaches SIGN ON with no processor check and the A/36 host's printer-unit chain names
# a printer unit block.  The volume comes from test/gate-volume.sh: the r5p
# fixture (a copy of r5 whose SSP configuration has the printer at 0.1), else
# SIM36_VOLUME.  SIM36_SSP75_VOLUME still names a pristine SSP 7.5 volume to
# use instead of SIM36_VOLUME.
set -eu
cd "$(dirname "$0")/.."
if [ -n "${SIM36_SSP75_VOLUME:-}" ]; then
    SIM36_VOLUME=$SIM36_SSP75_VOLUME
fi
. test/gate-common.sh
out=$("${PYTHON:-python3}" test/ipl-printer-rebuild.py)
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -F \
    "PASS: shipped PB-printer topology completed its IPL and W3 reached SIGN ON"
