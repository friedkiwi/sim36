#!/bin/sh
# The shipped printer topology on a volume whose SSP has its printer at 0.1
# (the r5p fixture): IPL, W3 signs on, SSP's printer chain and spool writer
# name the printer at 0.1, and a display SSP lacks (1.0) is told so.
set -eu
cd "$(dirname "$0")/.."
. test/gate-common.sh
"${PYTHON:-python3}" test/printer-topology.py
