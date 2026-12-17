#!/bin/sh
# docs/installing-ssp-5.1.md, end to end: needs SIM36_SSP51_MEDIA (the
# directory S36-5.25.zip was extracted into) and exits 77 without it.
#
# The gate's output is streamed as it runs, not collected first, so a run
# that stalls shows the step it stalled in.
set -eu

cd "$(dirname "$0")/.."
log=$(mktemp "${TMPDIR:-/tmp}/sim36-ssp51-gate.XXXXXX")
trap 'rm -f "$log" "$log.rc"' EXIT
{ "${PYTHON:-python3}" -u test/ssp51-install.py && echo 0 >"$log.rc" || echo $? >"$log.rc"; } 2>&1 | tee "$log"
rc=$(cat "$log.rc")
[ "$rc" -eq 77 ] && exit 77
grep -F "PASS: SSP 5.1 generated from the install media, installed the utilities and RPG II, ran an RPG program, and installed and ran IDDU" \
    "$log" >/dev/null
