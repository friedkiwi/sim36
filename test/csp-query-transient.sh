#!/bin/sh
# Transient 03 with +0 = 88: the control storage read SSP R4 and R5 #MSIPL
# make before the pseudo IPL of "IPL from disk".  On a System/36 the control
# storage loader ($NULC) reads +2..3 words of control storage from +4..5
# into the buffer at +6..8; #MSIPL reads the task table at 42A0 (R4 8 words,
# R5 40) and answers SYS-2847 "Other tasks are running" if it names one.
# SIM/36 answers with the table after IPL with no other task, leaves +1 and
# the storage past the read alone, and refuses a read outside the table.
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

# R4's block (#MSIPL at 1D52) with its buffer at 0C09 instead of 1D5B, R5's
# (1DE2) with its buffer at 0D09, and a read one word past the table; every
# buffer is filled with E2, as the module's storage is.
"${PYTHON:-python3}" - "$TMP/r4.bin" "$TMP/r5.bin" "$TMP/out.bin" "$TMP/code.bin" <<'PY'
import sys
open(sys.argv[1], 'wb').write(bytes.fromhex('8800000842A0000C09') + bytes([0xE2] * 39))
open(sys.argv[2], 'wb').write(bytes.fromhex('8800002842A0000D09') + bytes([0xE2] * 87))
open(sys.argv[3], 'wb').write(bytes.fromhex('8800000142C8000B09') + bytes([0xE2] * 7))
# SVC q=01, 50, transient 03, inline 00 00
open(sys.argv[4], 'wb').write(bytes.fromhex('F40150030000'))
PY

cat > "$TMP/run.sim" <<EOF
do $ROOT/test/advanced36-nolisten.sim
attach disk0 $SIM36_VOLUME ro
ipl pause
loadfile $TMP/r4.bin 0C00
loadfile $TMP/r5.bin 0D00
loadfile $TMP/out.bin 0B00
loadfile $TMP/code.bin 1000
trace csp
set pxr2 00
set xr2 0C00
set iar 1000
step 1
show cpu
dump 0C00 48
set xr2 0D00
set iar 1000
step 1
dump 0D00 60
set xr2 0B00
set iar 1000
step 1
dump 0B00 10
quit
EOF

out=$("$SIM36" -c "$TMP/run.sim" 2>&1)
[ -n "$VERBOSE" ] && echo "$out"

check "R4's read is traced                      " 'transient 03 ($NULC): +0 = 88 reads 8 control storage words from 42A0 into buffer 000C09'
check "call returns past six-byte SVC           " 'IAR 1006'
check "R4 buffer: header, +7 bits 3F off        " '000c00  88 00 00 08 42 a0 00 0c 09 ff ff 00 00 00 00 00'
check "R4 buffer ends after 16 bytes            " '000c10  00 00 00 00 00 00 00 00 00 e2 e2 e2 e2 e2 e2 e2'
check "R5's read is traced                      " 'transient 03 ($NULC): +0 = 88 reads 40 control storage words from 42A0 into buffer 000D09'
check "R5 buffer: header                        " '000d00  88 00 00 28 42 a0 00 0d 09 ff ff 00 00 00 00 00'
check "R5 buffer: no entries                    " '000d40  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00'
check "R5 buffer: FFFF at +72, fill, E2 after   " '000d50  00 ff ff bf a9 bf a9 bf a9 e2 e2 e2 e2 e2 e2 e2'
check "a read outside the table is refused      " 'word 42C8 is outside the one table modelled (42A0..42C7); buffer 000B09 UNCHANGED'
check "refused read leaves its buffer           " '000b00  88 00 00 01 42 c8 00 0b 09 e2 e2 e2 e2 e2 e2 e2'

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
