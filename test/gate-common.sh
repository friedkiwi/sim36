# Shared preamble for the gates that need the user-supplied volume.
#
# SIM36         the sim36 executable (default: build/linux-make/sim36)
# SIM36_VOLUME  a System/36 volume image; unset -> the gate is skipped
#               (test/gate-volume.sh may replace it with a volume built by
#               autoinstall: see SIM36_GATE_RELEASES there)
#
# Nothing from the volume is stored in the repository: the expected values
# below are byte offsets and trace texts, computed against the volume the
# user supplies at run time.
SIM36=${SIM36:-build/linux-make/sim36}
. test/gate-volume.sh
if [ -z "${SIM36_VOLUME:-}" ]; then
  if [ -n "${SIM36_GATE_RELEASES:-}" ]; then
    echo "SKIP: no volume (set SIM36_AUTOINSTALL_MEDIA to build one for ${SIM36_GATE_RELEASES}, or SIM36_VOLUME)"
  else
    echo "SKIP: no volume (set SIM36_VOLUME to a System/36 volume image)"
  fi
  exit 77
fi
if [ ! -x "$SIM36" ]; then
  echo "SKIP: no sim36 executable at $SIM36 (set SIM36)"
  exit 77
fi
ROOT=$PWD
TMP=$(mktemp -d)
# CTest runs these POSIX shell gates through Git for Windows.  Paths embedded
# in simulator command files are consumed by the native executable, so give
# it Windows paths rather than MSYS /d/... paths.
if command -v cygpath >/dev/null 2>&1; then
  ROOT=$(cygpath -m "$ROOT")
  TMP=$(cygpath -m "$TMP")
fi
trap 'rm -rf "$TMP"' EXIT
pass=0; fail=0
check() {   # check <name> <fixed-string pattern>
  if echo "$out" | grep -qF -- "$2"; then
    echo "  $1 PASS"; pass=$((pass + 1))
  else
    echo "  $1 FAIL  (looked for: $2)"; fail=$((fail + 1))
  fi
}
