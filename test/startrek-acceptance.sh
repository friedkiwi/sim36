#!/bin/sh
# Complete STARTREK acceptance path: restore from tape, FORMAT, RPGC, play,
# FROMLIBR to a new tape, BLDLIBR it back, recompile and play again.  It runs
# on an autoinstall volume (SIM36_GATE_RELEASES, see test/gate-volume.sh) or
# on the licensed SSP 7.5 volume.  FUNLIB remains in a caller/CI-owned
# checkout and both tapes and the writable volume copy live in a private
# temporary directory.
set -eu

cd "$(dirname "$0")/.."
. test/gate-volume.sh
if [ -z "${SIM36_VOLUME:-}" ] || [ ! -f "$SIM36_VOLUME" ]; then
    echo "SKIP: no volume (set SIM36_VOLUME, or SIM36_AUTOINSTALL_MEDIA for an autoinstall one)"
    exit 77
fi
if [ -z "${FUNLIB_DIR:-}" ] || [ ! -d "$FUNLIB_DIR" ]; then
    echo "SKIP: no pinned FUNLIB checkout (set FUNLIB_DIR)"
    exit 77
fi

work=$(mktemp -d)
cleanup() {
    find "$work" -depth -type f -delete 2>/dev/null || true
    find "$work" -depth -type d -empty -delete 2>/dev/null || true
}
trap cleanup EXIT HUP INT TERM

# SSP before release 6 refuses RECL on // COPY.
recl=
case $SIM36_VOLUME_RELEASE in
    licensed) ;;
    *) recl=--without-recl ;;
esac
"${PYTHON:-python3}" tools/build-startrek-tape.py "$work/install-tape" \
    --funlib-dir "$FUNLIB_DIR" $recl

# Each run gets distinct library names even if several runners share a host.
suffix=$(printf '%05d' "$$" | tail -c 6)
install_library="TS$suffix"
restore_library="TR$suffix"
export STARTREK_TAPE="$work/install-tape"
export STARTREK_EXPORT_TAPE="$work/export-tape"
export STARTREK_LIBRARY="$install_library"
export STARTREK_RESTORE_LIBRARY="$restore_library"
export STARTREK_TRACE=disk
export S36_PORT_BASE="${S36_PORT_BASE:-26300}"

runner="${SIM36:-$PWD/build/linux-make/sim36}"
export SIM36="$runner"
if command -v timeout >/dev/null 2>&1; then
    timeout 24m "${PYTHON:-python3}" test/startrek-acceptance.py
else
    "${PYTHON:-python3}" test/startrek-acceptance.py
fi
