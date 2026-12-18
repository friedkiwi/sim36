#!/bin/sh
# The Print key at MAIN prints the screen (SVC 43 command 62, Read Screen).
# See print-key-screen.py.
set -eu

cd "$(dirname "$0")/.."
. test/gate-common.sh
out=$("${PYTHON:-python3}" test/print-key-screen.py) || { printf '%s\n' "$out"; exit 1; }
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -F " 0 failed"
