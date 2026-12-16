#!/bin/sh
# autoinstall from a pre-populated media cache, with downloads off.
#
# SIM36_AUTOINSTALL_MEDIA  a folder holding the bitsavers files the release
#                          needs, under their own names (S36-5.25.zip,
#                          S36_R01.zip, ...; subfolders are searched).  Unset:
#                          the gate is skipped.  The files are licensed IBM
#                          media and never part of the repository.
# SIM36_AUTOINSTALL_RELEASE  the release to install (default 51)
# S36_PORT_BASE            the multiplexer port (default 2300)
#
# The gate never needs the network: the files are linked into a temporary
# cache, and `autoinstall --offline` refuses to download.  The cache still
# checks each file against the definition's SHA-256 pin.
#
# A release whose definition says `works` must reach its success check.  A
# `blocked` one is run with --force and must get through the generation to
# the IPL from the fixed disk; the gate then reports where it stopped.
set -u
SIM36=${SIM36:-build/linux-make/sim36}
MEDIA=${SIM36_AUTOINSTALL_MEDIA:-}
RELEASE=${SIM36_AUTOINSTALL_RELEASE:-51}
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

echo "set terminal multiplex off" > "$TMP/list.sim"
status=$(printf 'autoinstall list\nquit\n' | "$SIM36" -c "$TMP/list.sim" 2>&1 | awk -F' [|] ' -v r="$RELEASE" '$1 ~ "^"r" *$" { print $3 }')
case $status in
    works) force= ;;
    blocked*) force=--force ;;
    *) echo "FAIL: release $RELEASE is not defined"; exit 1 ;;
esac
echo "release $RELEASE: $status"

# 200 MB, blank, as `create disk0 <file> 200M` makes it.
: > "$TMP/disk.img"
dd if=/dev/zero of="$TMP/disk.img" bs=1 count=0 seek=209715200 2>/dev/null

# The multiplexer is moved in the startup file, before it first listens.
echo "set terminal multiplex listen 127.0.0.1:$PORT" > "$TMP/start.sim"
cat > "$TMP/run.sim" <<SIM
set autoinstall cache $cache
attach disk0 $disk
autoinstall $RELEASE --offline --yes $force
console show
stop
quit
SIM
"$SIM36" -c "$TMP/start.sim" -s "$TMP/run.sim" > "$TMP/out.txt" 2>&1
grep -v '^console: ' "$TMP/out.txt" | sed -n '/autoinstall /,$p'

if grep -q "^autoinstall: .* installed on " "$TMP/out.txt"; then
    echo "PASS: autoinstall $RELEASE reached its success check offline"
    exit 0
fi
if [ -n "$force" ] && grep -q "^autoinstall: IPL from the fixed disk" "$TMP/out.txt"; then
    echo "PASS: autoinstall $RELEASE completed the generation offline; it is blocked after that ($status)"
    exit 0
fi
echo "FAIL: autoinstall $RELEASE"
exit 1
