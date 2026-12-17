#!/bin/sh
# A diskette attached read-only is a write-protected diskette: SSP 7.5's
# SAVE, DELETE and INIT end with SSP's own write-protect messages and the
# operator's options, the machine never stops, a read-only diskette still
# restores (TOLIBR), and the retry option works once the diskette is made
# writable.
set -eu
cd "$(dirname "$0")/.."
. test/gate-common.sh
"${PYTHON:-python3}" test/diskette-write-protect.py
