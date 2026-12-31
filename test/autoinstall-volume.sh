#!/bin/sh
# The autoinstall_volume_<release> fixture: builds the volume the volume gates
# run on in place of the licensed SSP 7.5 one (test/gate-volume.sh).
#
#   autoinstall-volume.sh <release>
#
# SIM36_AUTOINSTALL_MEDIA    a folder holding the bitsavers files the release
#                            needs, under their own names; unset: skipped
# SIM36_AUTOINSTALL_VOLUMES  where the volume goes, as <release>.img
#
# A volume already there is kept: delete it (or the folder) to rebuild.  The
# build is `autoinstall <release> --offline --yes`: SSP and every licensed
# program the release installs, then STOP SYSTEM and power off.  On r5,
# test/autoinstall-volume-setup.py then configures display stations at
# 0.1..0.6 with CNFIGSSP (needs Python; S36_PORT_BASE moves its port).  The gates
# attach it overlay or read-only, or copy it, so it stays as installed.
#
# The volume is IBM software installed from licensed media: it stays on this
# machine, like the media.  CI deletes it at the end of the job and never
# uploads it.
set -u
release=${1:?usage: autoinstall-volume.sh <release>}
SIM36=${SIM36:-build/linux-make/sim36}
MEDIA=${SIM36_AUTOINSTALL_MEDIA:-}
OUT=${SIM36_AUTOINSTALL_VOLUMES:?set SIM36_AUTOINSTALL_VOLUMES}
volume=$OUT/$release.img
if [ -f "$volume" ]; then
    echo "volume: $volume (kept from an earlier run)"
    exit 0
fi
if [ -z "$MEDIA" ] || [ ! -d "$MEDIA" ]; then
    echo "SKIP: set SIM36_AUTOINSTALL_MEDIA to a folder holding the bitsavers media"
    exit 77
fi
if [ ! -x "$SIM36" ]; then
    echo "SKIP: no sim36 executable at $SIM36 (set SIM36)"
    exit 77
fi
mkdir -p "$OUT"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP" "$volume.part"' EXIT
mkdir -p "$TMP/cache/downloads"
find "$MEDIA" -maxdepth 4 -type f \( -name '*.zip' -o -name '*.IMD' -o -name '*.bin' \) | while read -r f; do
    name=$(basename "$f")
    [ -e "$TMP/cache/downloads/$name" ] || ln -s "$f" "$TMP/cache/downloads/$name" 2>/dev/null ||
        cp "$f" "$TMP/cache/downloads/$name"
done
cache=$TMP/cache
part=$volume.part
if command -v cygpath >/dev/null 2>&1; then
    cache=$(cygpath -m "$cache")
    part=$(cygpath -m "$part")
fi
rm -f "$volume.part"
echo "set terminal multiplex off" > "$TMP/quiet.sim"
size=$(printf 'autoinstall media %s\nquit\n' "$release" | "$SIM36" -c "$TMP/quiet.sim" |
    sed -n 's/^disk size: \([0-9]*M\).*/\1/p')
if [ -z "$size" ]; then
    echo "FAIL: 'autoinstall media $release' shows no disk size"
    exit 1
fi
cat > "$TMP/run.sim" <<SIM
set terminal multiplex off
set autoinstall cache $cache
create disk0 $part $size
autoinstall $release --offline --yes
quit
SIM
start=$(date +%s)
"$SIM36" -s "$TMP/run.sim" > "$TMP/out.txt" 2>&1
seconds=$(( $(date +%s) - start ))
# The installation's own progress lines only: no guest screens.
grep '^autoinstall: ' "$TMP/out.txt" | tail -40
if grep -q '^autoinstall: done: ' "$TMP/out.txt"; then
    # The display stations the gates' machines have, where the release's
    # configuration lacks them (test/autoinstall-volume-setup.py).
    case $release in
        r5)
            if ! "${PYTHON:-python3}" "$(dirname "$0")/autoinstall-volume-setup.py" "$part"; then
                echo "FAIL: configuring the display stations on the $release volume"
                exit 1
            fi ;;
    esac
    mv "$volume.part" "$volume"
    echo "PASS: autoinstall $release built $volume in ${seconds} s"
    exit 0
fi
echo "FAIL: autoinstall $release did not finish (${seconds} s)"
exit 1
