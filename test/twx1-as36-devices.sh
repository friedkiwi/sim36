#!/bin/sh
# Twinax terminals on the Advanced/36 CSP.  See twx1-as36-devices.py.
set -eu

cd "$(dirname "$0")/.."
. test/gate-common.sh
# 0.1 has to be a 27x132 display and 1.0 a printer, as the r5 volume's setup
# configures them.  The licensed SSP 7.5 volume lists on 0.1 at 24x80.
if [ "$SIM36_VOLUME_RELEASE" = licensed ]; then
  echo "SKIP: the licensed volume does not configure 0.1 as a 27x132 display"
  exit 77
fi
out=$("${PYTHON:-python3}" test/twx1-as36-devices.py)
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -F "PASS: "
