#!/bin/sh
# The monitor changes the SSP work-station configuration input, not a runtime
# QH53 object.  `show wsconfig` finds the station's WSC record through the
# volume's own system configuration record (the table is at a different
# sector on SSP 7.5 than on the releases autoinstall builds), so this gate
# takes the location from the command, then checks the exact fields #SVTUB
# reads and that nothing else on the volume moved.
set -e
cd "$(dirname "$0")/.."
. test/probe-common.sh
check() {
    if [ "$2" = "$3" ]; then
        echo "  PASS  $1"; pass=$((pass + 1))
    else
        echo "  FAIL  $1 (got '$2', expected '$3')"; fail=$((fail + 1))
    fi
}

cp "$SIM36_VOLUME" "$TMP/original.img"
cp "$SIM36_VOLUME" "$TMP/volume.img"
chmod u+w "$TMP/volume.img"

cat > "$TMP/config.sim" <<EOF
set machine model advanced36
set machine ipl-type unattend
set machine ipl-source disk
attach disk0 volume.img rw
set station 0.0 role console
set station 0.0 device-code 11
ipl pause
EOF

run_command() {
    printf '%s\nquit\n' "$1" | "$SIM36" -c "$TMP/config.sim" 2>&1
}
bytes() {   # bytes <absolute-offset> <count> -> hex
    od -An -tx1 -j "$1" -N "$2" "$TMP/volume.img" | tr -d ' \n'
}
# The byte offsets, relative to the record, at which the WSC table's sectors
# around the record differ from the original copy; empty when they do not.
# (Elsewhere the volume legitimately changes: `ipl pause` rebuilds the UDT.)
changed() {
    cmp -l "$TMP/original.img" "$TMP/volume.img" |
        awk -v base="$1" '{ o = $1 - 1 - base; if (o >= -512 && o < 512) { printf "%s%d", sep, o; sep = " " } }'
}

# W1, the console's record, is on every volume: autoinstall builds it on
# every release, and the r5 fixture adds W2..W7.
out=$(run_command 'set wsconfig W1 message-session 1234')
where=$(echo "$out" | sed -n 's/.*volume WSC W1 at sector \([0-9]*\) offset \([0-9A-F]*\):.*/\1 \2/p' | tail -1)
if [ -z "$where" ]; then
    echo "$out" | grep -E 'error|WSC' || true
    echo "  FAIL  wsconfig located W1's record"; echo "0 passed, 1 failed"; exit 1
fi
set -- $where
record=$(( $1 * 256 + 0x$2 ))
echo "  W1's WSC record is at volume byte $record (sector $1 offset $2)"
check "the record found is W1's (+1..3 = W1, display)" "$(bytes $((record + 1)) 3)" "e6f1c0"
check "command reports the selected WSC input" \
      "$(echo "$out" | grep -o 'cfg+4=80, alternate QH53 key=1234' | tail -1)" \
      "cfg+4=80, alternate QH53 key=1234"
check "message-session writes cfg+4" "$(bytes $((record + 4)) 1)" "80"
check "message-session writes the alternate key at cfg+11..12" "$(bytes $((record + 11)) 2)" "1234"
unexpected=$(for offset in $(changed "$record"); do
    case $offset in 4|11|12) ;; *) printf '%s ' "$offset" ;; esac
done)
check "nothing but cfg+4 and cfg+11..12 changed around the record" "$unexpected" ""

out=$(run_command 'set wsconfig W1 physical')
check "physical command reports the inverse selection" \
      "$(echo "$out" | grep -o 'cfg+4=C0, alternate QH53 key=0000' | tail -1)" \
      "cfg+4=C0, alternate QH53 key=0000"
check "physical restores the selector" "$(bytes $((record + 4)) 1)" "c0"
check "physical clears the alternate key" "$(bytes $((record + 11)) 2)" "0000"
unexpected=$(for offset in $(changed "$record"); do
    case $offset in 4|11|12) ;; *) printf '%s ' "$offset" ;; esac
done)
check "still nothing but cfg+4 and cfg+11..12 changed around the record" "$unexpected" ""

# A station the volume does not configure is refused and nothing is written.
cp "$TMP/volume.img" "$TMP/before.img"
out=$(run_command 'set wsconfig Z9 physical')
check "an unconfigured station is refused" \
      "$(echo "$out" | grep -o 'no WSC record for Z9: the WSC table at sector [0-9]* has no record for work station Z9' | sed 's/sector [0-9]*/sector N/' | tail -1)" \
      "no WSC record for Z9: the WSC table at sector N has no record for work station Z9"
if cmp -s "$TMP/before.img" "$TMP/volume.img"; then same=yes; else same=no; fi
check "a refused command writes nothing" "$same" "yes"

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ] || exit 1
