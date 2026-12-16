#!/bin/sh
# docs/installing-ssp-5.1.md, end to end: needs SIM36_SSP51_MEDIA (the
# directory S36-5.25.zip was extracted into) and exits 77 without it.
set -eu

cd "$(dirname "$0")/.."
out=$("${PYTHON:-python3}" test/ssp51-install.py) && rc=0 || rc=$?
printf '%s\n' "$out"
[ "$rc" -eq 77 ] && exit 77
printf '%s\n' "$out" | grep -F \
    "PASS: SSP 5.1 generated from the install media, IPLed from disk, signed on and ran CATALOG"
