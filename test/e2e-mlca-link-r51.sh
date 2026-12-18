#!/bin/sh
# The MLCA link level on SSP 5.1 (a 5364) against a local QA concentrator,
# with no APPC conversation: ENABLE, the XID exchange, SNRM/UA, the BIND and
# the session group (STRTGRP, STATUS APPC).  test/mlca-primary.sh already
# checks exactly that; this runs it on the autoinstall_volume_r5_1 fixture's
# volume instead of installing a 5.1 system of its own (about ten minutes),
# and adds no checks of its own.
#
# SIM36_AUTOINSTALL_VOLUMES  the fixture folder; skipped without r5.1.img
# SNUSNU_QA_CONCENTRATOR / SNUSNU_DIR  as for mlca-primary.sh
set -u
cd "$(dirname "$0")/.."
volume=${SIM36_AUTOINSTALL_VOLUMES:-}/r5.1.img
if [ -z "${SIM36_AUTOINSTALL_VOLUMES:-}" ] || [ ! -f "$volume" ]; then
  echo "SKIP: no autoinstall r5.1 volume (the autoinstall_volume_r5_1 fixture builds it; SIM36_GATE_VOLUME_RELEASES)"
  exit 77
fi
echo "volume: r5.1"
SIM36_MLCA_PRIMARY_VOLUME=$volume exec sh test/mlca-primary.sh
