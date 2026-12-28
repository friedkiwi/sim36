#!/bin/sh
# A synchronous SVC 10 that keeps its caller (Q bit 7 on) hands the callee
# the caller's ARR and PSR.  The request-block build makes the callee's
# request block a COPY of the caller's (a memcpy) and neither it nor
# transfer activation rewrites rb+23 or rb+30.  R3 SSP's #IANZ returns through the ARR
# it was entered with; a zero ARR sends it to 0000.
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

"${PYTHON:-python3}" test/build-no-return-transfer-vectors.py \
    "$TMP/blocks.bin" "$TMP/code.bin" "$TMP/target.bin"

# The caller: BC always,$1004 leaves ARR 1004, then CLI sets a known PSR
# (equal, 01) and SVC 10 Q=01 calls the target through the same transfer
# entry the no-return gate uses.
"${PYTHON:-python3}" - "$TMP/code.bin" <<'PY'
import sys
code = bytearray(open(sys.argv[1], "rb").read())
code[0x00:0x04] = bytes([0xC0, 0x00, 0x10, 0x04])              # 1000 BC q=00 (no condition: always),$1004
code[0x04:0x08] = bytes([0x3D, 0x00, 0x10, 0x0F])              # 1004 CLI $100F,00 -> equal
code[0x08:0x0E] = bytes([0xF4, 0x01, 0x10, 0x0D, 0x40, 0x00])  # 1008 SVC 10 Q=01
code[0x0F] = 0x00
open(sys.argv[1], "wb").write(code)
PY

cat > "$TMP/run.sim" <<EOF
do $ROOT/test/advanced36-nolisten.sim
attach disk0 $SIM36_VOLUME overlay
ipl pause
load main $TMP/blocks.bin 0C00
load main $TMP/code.bin 1000
load main $TMP/target.bin 2000
trace csp
set iar 1000
step 3
show cpu
quit
EOF

out=$("$SIM36" -c "$TMP/run.sim" 2>&1)
[ -n "$VERBOSE" ] && echo "$out"

check "10  the call reaches the callee       " \
      'SVC 10: transferred to 2000'
check "10  the callee inherits ARR and PSR   " \
      'SVC 10: the callee inherits ARR 1004 and PSR 01'
check "10  the callee runs with the ARR      " \
      'IAR 2000  ARR 1004'

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
