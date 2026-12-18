#!/bin/sh
# LISTLIBR lists source members on the display without a processor check.
# The gate makes the library it lists (test/gate_content.py: BLDLIBR, a
# source member entered with SEU, SYSLIST CRT), so any SSP volume serves.
set -eu

cd "$(dirname "$0")/.."
. test/gate-common.sh
out=$(S36_LIST_MAKE_LIBRARY=1 "${PYTHON:-python3}" test/list-all-regression.py)
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -F \
    "PASS: LIST ALL displayed source without a processor check"
