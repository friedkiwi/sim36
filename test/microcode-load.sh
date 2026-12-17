#!/bin/sh
# docs/microcode.md, end to end: generates R3 (5360), R4 (5362) and SSP 5.1
# (5364) with the functional microcode.  Needs SIM36_RELEASE_MEDIA (the
# directory holding the bitsavers release files) and exits 77 without it.
set -eu

cd "$(dirname "$0")/.."
out=$("${PYTHON:-python3}" test/microcode-load.py) && rc=0 || rc=$?
printf '%s\n' "$out"
[ "$rc" -eq 77 ] && exit 77
printf '%s\n' "$out" | grep -F "PASS: every run generated without SYS-3913 and IPLed from disk"
