#!/bin/sh
# The real-time NutiTimer SLIH boundary: a type-2 timer registered through
# SVC 50 operation 20 expires, nutimih advances the machine date timer and
# re-arms for a day, and nothing is posted to the guest.  The driver
# (test/timer-expiry.py) checks every line itself and exits non-zero on the
# first missing one; it exits 77 without SIM36_VOLUME.
set -u
cd "$(dirname "$0")/.."
exec "${PYTHON:-python3}" test/timer-expiry.py
