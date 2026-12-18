#!/bin/sh
# A 27x132 listing on a 3180 Model 2 station renders on a 27x132 TN5250
# client, and a 24x80 client on such a station is reported to the operator
# (test/wide-listing-regression.py).
set -eu

cd "$(dirname "$0")/.."
. test/gate-common.sh
# The station has to be one SSP's own configuration makes 27x132.  The r5
# volume's setup configures 0.1..0.6 as 3180 Model 2 displays; the licensed
# SSP 7.5 volume lists on 0.1 at 24x80, so there is nothing to check there.
if [ "$SIM36_VOLUME_RELEASE" = licensed ]; then
  echo "SKIP: the licensed volume does not configure 0.1 as a 27x132 display"
  exit 77
fi
out=$("${PYTHON:-python3}" test/wide-listing-regression.py)
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -F \
    "PASS: a 27x132 listing renders on a 27x132 terminal, and a 24x80 one is reported"
