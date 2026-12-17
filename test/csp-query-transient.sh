#!/bin/sh
# Transient 03 with a chained header of 88: the control storage query SSP
# R4 and R5 #MSIPL make before the pseudo IPL of "IPL from disk".  SLIC
# answers a chained header without bit 10 by not walking it, and no decode
# of a control storage processor's answer exists, so the caller's buffer
# must come back unchanged and the trace must say what SSP R4 reads there
# (SYS-2847 when +7 bits 3F are not all off).
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

# Block at 0C00 shaped like R4 #MSIPL's at 1D52: +0 88, +2..4 000842,
# +5 A0, +6..8 the buffer just past it (real 000C09), buffer filled with
# E2 as the module's storage is.
"${PYTHON:-python3}" - "$TMP/blk.bin" "$TMP/code.bin" <<'PY'
import sys
open(sys.argv[1], 'wb').write(bytes.fromhex('8800000842A0000C09') + bytes([0xE2] * 23))
# SVC q=01, 50, transient 03, inline 00 00
open(sys.argv[2], 'wb').write(bytes.fromhex('F40150030000'))
PY

cat > "$TMP/run.sim" <<EOF
do $ROOT/test/advanced36-nolisten.sim
attach disk0 $SIM36_VOLUME ro
ipl pause
loadfile $TMP/blk.bin 0C00
loadfile $TMP/code.bin 1000
trace csp
set pxr2 00
set xr2 0C00
set iar 1000
step 1
show cpu
dump 0C00 32
quit
EOF

out=$("$SIM36" -c "$TMP/run.sim" 2>&1)
[ -n "$VERBOSE" ] && echo "$out"

check "chained header without bit 10 not walked" 'has +0 = 88 (bit 08 without bit 10) - chain not walked'
check "query recognised with its operands       " '+2..4 = 000842, +5 = A0, buffer +6..8 = 000C09'
check "buffer left unchanged and +7 reported    " 'buffer at 000C09 is UNCHANGED - its +7 is E2'
check "call returns past six-byte SVC           " 'IAR 1006'
check "+1 cleared, buffer still E2              " '000c00  88 00 00 08 42 a0 00 0c 09 e2 e2 e2 e2 e2 e2 e2'
check "buffer +7..+22 still E2                  " '000c10  e2 e2 e2 e2 e2 e2 e2 e2 e2 e2 e2 e2 e2 e2 e2 e2'

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
