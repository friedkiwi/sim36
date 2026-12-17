#!/bin/sh
# autoinstall from a pre-populated media cache, with downloads off.
#
# SIM36_AUTOINSTALL_MEDIA  a folder holding the bitsavers files the release
#                          needs, under their own names (S36-5.25.zip,
#                          S36_R01.zip, ...; subfolders are searched).  Unset:
#                          the gate is skipped.  The files are licensed IBM
#                          media and never part of the repository.
# SIM36_AUTOINSTALL_RELEASE  the release to install (default r5.1)
# S36_PORT_BASE            the multiplexer port (default 2300)
#
# The gate never needs the network: the files are linked into a temporary
# cache, and `autoinstall --offline` refuses to download.  The cache still
# checks each file against the definition's SHA-256 pin.
#
# A release whose definition says `works` must install SSP and every licensed
# program it does not skip, pass its success check and the licensed-program
# checks (`--check`: SEU edits a member, RPGC compiles it and it runs, Query,
# IDDU and BASIC start), and end powered off ("autoinstall: done:").  A
# `blocked` one is run with --force and must get through the generation to
# the IPL from the fixed disk; the gate then reports where it stopped.
set -u
SIM36=${SIM36:-build/linux-make/sim36}
MEDIA=${SIM36_AUTOINSTALL_MEDIA:-}
RELEASE=${SIM36_AUTOINSTALL_RELEASE:-r5.1}
PORT=${S36_PORT_BASE:-2300}
if [ -z "$MEDIA" ] || [ ! -d "$MEDIA" ]; then
    echo "SKIP: set SIM36_AUTOINSTALL_MEDIA to a folder holding the bitsavers media"
    exit 77
fi
if [ ! -x "$SIM36" ]; then
    echo "SKIP: no sim36 executable at $SIM36 (set SIM36)"
    exit 77
fi
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/cache/downloads"
find "$MEDIA" -maxdepth 4 -type f \( -name '*.zip' -o -name '*.IMD' \) | while read -r f; do
    name=$(basename "$f")
    [ -e "$TMP/cache/downloads/$name" ] || ln -s "$f" "$TMP/cache/downloads/$name" 2>/dev/null ||
        cp "$f" "$TMP/cache/downloads/$name"
done
cache=$TMP/cache
disk=$TMP/disk.img
if command -v cygpath >/dev/null 2>&1; then
    cache=$(cygpath -m "$cache")
    disk=$(cygpath -m "$disk")
fi

# The line type SETCOMM set holds across IPLs and Query/36: two more
# sessions each IPL the disk, sign on, run QRY, and require STATUS COMM to
# show line 1 NONSWITCHED.  SSP keeps that setting in the task work area,
# where a swap area once overwrote it.
line_type_holds() {
    cat > "$TMP/comm.sim" <<SIM
attach disk0 $disk
ipl
wait idle 300
console send Enter
wait idle 120
console put 6 56 QSECOFR
console put 18 56 120000
console send Enter
wait idle 120
console send Enter
wait idle 120
console put 22 3 QRY
console send Enter
wait idle 300
console send F7
wait idle 120
console put 22 3 STATUS COMM
console send Enter
wait idle 120
console send F7
wait idle 120
quit
SIM
    for n in 1 2; do
        "$SIM36" -c "$TMP/list.sim" -s "$TMP/comm.sim" > "$TMP/comm$n.txt" 2>&1
        if ! grep -q "^console: PUT 4,34 'NONSWITCHED" "$TMP/comm$n.txt"; then
            grep -e "^console: PUT 4,34" -e "SYS-" "$TMP/comm$n.txt" | head -5
            echo "FAIL: after IPL $n and QRY, STATUS COMM does not show line 1 NONSWITCHED"
            return 1
        fi
    done
    echo "PASS: line 1 is still NONSWITCHED after two more IPLs, each with QRY"
    return 0
}

echo "set terminal multiplex off" > "$TMP/list.sim"
printf 'autoinstall list\nquit\n' | "$SIM36" -c "$TMP/list.sim" > "$TMP/list.txt" 2>&1
status=$(awk -F' [|] ' -v r="$RELEASE" '{ sub(/^sim36> /, "", $1) } $1 ~ "^"r" *$" { gsub(/ +$/, "", $3); print $3 }' "$TMP/list.txt")
case $status in
    works) force= ;;
    blocked*) force=--force ;;
    *) echo "FAIL: release $RELEASE is not defined"; exit 1 ;;
esac
echo "release $RELEASE: $status"

# The multiplexer is moved in the startup file, before it first listens.
echo "set terminal multiplex listen 127.0.0.1:$PORT" > "$TMP/start.sim"
cat > "$TMP/run.sim" <<SIM
set autoinstall cache $cache
create disk0 $disk 200M
autoinstall $RELEASE --offline --yes --check $force
quit
SIM
"$SIM36" -c "$TMP/start.sim" -s "$TMP/run.sim" > "$TMP/out.txt" 2>&1
grep -v -e '^console: ' -e '^printer ' "$TMP/out.txt" | sed -n '/autoinstall /,$p'

if grep -q "^autoinstall: done: " "$TMP/out.txt"; then
    echo "PASS: autoinstall $RELEASE installed SSP and its licensed programs offline, checked them and powered off"
    # The disk alone must IPL as the model the installation used: a new
    # session attaches it and IPLs with no 'set machine model'.
    model=$(sed -n 's/^autoinstall: IPL from volume .* (model \(.*\))$/\1/p' "$TMP/out.txt" | head -1)
    cat > "$TMP/ipl.sim" <<SIM
attach disk0 $disk
ipl
wait idle 300
show machine
quit
SIM
    "$SIM36" -c "$TMP/list.sim" -s "$TMP/ipl.sim" > "$TMP/ipl.txt" 2>&1
    if grep -q "machine model $model:" "$TMP/ipl.txt" && grep -q "chosen by *disk:" "$TMP/ipl.txt"; then
        echo "PASS: a plain 'ipl' of the disk runs as a $model, chosen from the disk"
        if grep -q "(SETCOMM)" "$TMP/out.txt"; then
            line_type_holds || exit 1
        fi
        exit 0
    fi
    grep -e "machine model" -e "chosen by" "$TMP/ipl.txt"
    echo "FAIL: a plain 'ipl' of the disk does not run as the $model it was installed on"
    exit 1
fi
if [ -n "$force" ] && grep -q "^autoinstall: IPL from the fixed disk" "$TMP/out.txt"; then
    echo "PASS: autoinstall $RELEASE completed the generation offline; it is blocked after that ($status)"
    exit 0
fi
echo "FAIL: autoinstall $RELEASE"
exit 1
