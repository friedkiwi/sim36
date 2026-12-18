#!/bin/sh
# LISTLIBR lists source members on the display without a processor check.
# The gate makes the library it lists (test/gate_content.py: BLDLIBR, a
# source member entered with SEU, SYSLIST CRT), so any SSP volume serves.
#
# It runs on the console (W1): the r5 volume configures 0.1..0.6 as 3180
# Model 2 displays, and SSP lists on those in the 27x132 mode, which the
# test client (an IBM-3179-2, 24x80) cannot show.
set -eu

cd "$(dirname "$0")/.."
. test/gate-common.sh
out=$(S36_LIST_MAKE_LIBRARY=1 S36_LIST_STATIONS=0 S36_LIST_STATION=W1 "${PYTHON:-python3}" test/list-all-regression.py)
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -F \
    "PASS: LIST ALL displayed source without a processor check"
