#!/bin/sh
# The licensed programs on the licensed SSP 7.5 volume (SEU, RPG II, COBOL, POP,
# BASIC, Query/36, IDDU, SDA, DFU, WSU, DisplayWrite/36), driven as an operator drives
# them, with our own programs and text: test/ssp75-lpp-regression.py.  Needs
# SIM36_VOLUME, the licensed volume (attached as an overlay); skipped
# without it.
set -eu
cd "$(dirname "$0")/.."
SIM36_VOLUME_SOURCE=licensed
export SIM36_VOLUME_SOURCE
. test/gate-common.sh
"${PYTHON:-python3}" test/ssp75-lpp-regression.py
