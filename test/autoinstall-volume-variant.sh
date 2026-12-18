#!/bin/sh
# The autoinstall_volume_<variant> fixtures: a volume derived from one the
# autoinstall_volume_<release> fixture built, by reconfiguring a copy of it
# rather than installing again (test/gate-volume.sh picks it like a release).
#
#   autoinstall-volume-variant.sh <variant>
#
#   r5p  a copy of r5.img with SSP's printer at 0.1 and display stations at
#        0.2..0.6: the shipped printer topology (etc/sim36.sim,
#        test/default-printer-machine.sim.in).  CNFIGSSP on the copy takes
#        about 15 s (test/autoinstall-volume-setup.py --layout r5p).
#
# SIM36_AUTOINSTALL_VOLUMES  where both volumes are, as <name>.img
#
# A variant already there is kept: delete it to rebuild.  Without its base
# volume (no SIM36_AUTOINSTALL_MEDIA to build it) the fixture skips.  The
# volume is IBM software installed from licensed media, like its base: it
# stays on this machine.
set -u
variant=${1:?usage: autoinstall-volume-variant.sh <variant>}
SIM36=${SIM36:-build/linux-make/sim36}
OUT=${SIM36_AUTOINSTALL_VOLUMES:?set SIM36_AUTOINSTALL_VOLUMES}
case $variant in
    r5p) base=r5; layout=r5p ;;
    *) echo "FAIL: unknown volume variant $variant"; exit 2 ;;
esac
volume=$OUT/$variant.img
if [ -f "$volume" ]; then
    echo "volume: $volume (kept from an earlier run)"
    exit 0
fi
if [ ! -f "$OUT/$base.img" ]; then
    echo "SKIP: no $base volume to derive $variant from (autoinstall_volume_$base builds it)"
    exit 77
fi
if [ ! -x "$SIM36" ]; then
    echo "SKIP: no sim36 executable at $SIM36 (set SIM36)"
    exit 77
fi
trap 'rm -f "$volume.part"' EXIT
cp "$OUT/$base.img" "$volume.part" || exit 1
part=$volume.part
if command -v cygpath >/dev/null 2>&1; then
    part=$(cygpath -m "$part")
fi
start=$(date +%s)
if ! "${PYTHON:-python3}" "$(dirname "$0")/autoinstall-volume-setup.py" --layout "$layout" "$part"; then
    echo "FAIL: configuring $variant on a copy of $base"
    exit 1
fi
mv "$volume.part" "$volume"
echo "PASS: $variant built from $base in $(( $(date +%s) - start )) s: $volume"
exit 0
