#!/bin/sh
# Twinax terminals on the Advanced/36 CSP.  See twx1-as36-devices.py.
set -eu

cd "$(dirname "$0")/.."
. test/gate-common.sh
out=$("${PYTHON:-python3}" test/twx1-as36-devices.py)
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -F "PASS: "
