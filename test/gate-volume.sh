# Chooses the volume a volume gate runs on.  Sourced by gate-common.sh;
# test/sim36env.py does the same for the Python drivers.
#
# SIM36_GATE_RELEASES       the autoinstall releases this gate runs on, best
#                           first (set by CMakeLists.txt; empty: the gate
#                           needs the licensed SSP 7.5 volume)
# SIM36_AUTOINSTALL_VOLUMES a folder of volumes built by autoinstall, one per
#                           release, named <release>.img (CMake points it at
#                           <build>/autoinstall-volumes; the
#                           autoinstall_volume_<release> fixture fills it)
# SIM36_VOLUME              the licensed SSP 7.5 volume
# SIM36_VOLUME_SOURCE       auto (default): an autoinstall volume when the gate
#                           takes one and it exists, else SIM36_VOLUME;
#                           licensed: SIM36_VOLUME only; autoinstall: an
#                           autoinstall volume only
#
# Exports SIM36_VOLUME (empty when there is none: the caller skips) and
# SIM36_VOLUME_RELEASE (the release id, or "licensed").
sim36_gate_volume() {
  SIM36_VOLUME_RELEASE=
  case ${SIM36_VOLUME_SOURCE:-auto} in
    auto|autoinstall)
      if [ -n "${SIM36_AUTOINSTALL_VOLUMES:-}" ]; then
        for r in ${SIM36_GATE_RELEASES:-}; do
          if [ -f "$SIM36_AUTOINSTALL_VOLUMES/$r.img" ]; then
            SIM36_VOLUME=$SIM36_AUTOINSTALL_VOLUMES/$r.img
            SIM36_VOLUME_RELEASE=$r
            break
          fi
        done
      fi
      if [ -z "$SIM36_VOLUME_RELEASE" ] && [ "${SIM36_VOLUME_SOURCE:-auto}" = autoinstall ]; then
        SIM36_VOLUME=
      fi ;;
    licensed) ;;
    *) echo "SIM36_VOLUME_SOURCE must be auto, licensed or autoinstall" >&2; exit 2 ;;
  esac
  if [ -z "$SIM36_VOLUME_RELEASE" ] && [ -n "${SIM36_VOLUME:-}" ]; then
    SIM36_VOLUME_RELEASE=licensed
  fi
  export SIM36_VOLUME SIM36_VOLUME_RELEASE
  if [ -n "$SIM36_VOLUME_RELEASE" ]; then
    echo "volume: $SIM36_VOLUME_RELEASE"
  fi
}
sim36_gate_volume
