#!/bin/sh
# The real-time timer interrupt handler boundary: a control-80 timer registered
# through SVC 50 operation 20 expires once, and its kept element is completed
# to the owning task's complete queue (the ACE post); nothing re-arms.  The driver
# (test/timer-expiry.py) checks every line itself and exits non-zero on the
# first missing one; it exits 77 without SIM36_VOLUME.
set -u
cd "$(dirname "$0")/.."
exec "${PYTHON:-python3}" test/timer-expiry.py
