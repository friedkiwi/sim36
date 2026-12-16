#!/bin/sh
# SSP 7.5 formats a zero-filled diskette (INIT ...,FORMAT2), writes a library
# member and a disk file to it and reads both back, with no SYS-2038.  Set
# SIM36_DISKETTE to an IBM-written diskette image to repeat the round trip on
# a private copy of it.
set -eu
cd "$(dirname "$0")/.."
. test/gate-common.sh
"${PYTHON:-python3}" test/diskette-round-trip.py
