#!/bin/sh
# The real-time NutiTimer SLIH boundary: a control-80 timer registered
# through SVC 50 operation 20 expires once, and its kept element is completed
# to the owning task's complete queue (nupostac); nothing re-arms.  The driver
# (test/timer-expiry.py) checks every line itself and exits non-zero on the
# first missing one; it exits 77 without SIM36_VOLUME.
set -u
cd "$(dirname "$0")/.."
exec "${PYTHON:-python3}" test/timer-expiry.py
