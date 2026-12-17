#!/bin/sh
# STOP SYSTEM from the console's MAIN menu lights its message-waiting light
# (#CMCI queued SYS-5677 for it).  See stop-system-message-waiting.py.
set -eu

cd "$(dirname "$0")/.."
. test/gate-common.sh
out=$("${PYTHON:-python3}" test/stop-system-message-waiting.py) || { printf '%s\n' "$out"; exit 1; }
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -F " 0 failed"
