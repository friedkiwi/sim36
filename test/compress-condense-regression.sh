#!/bin/sh
# COMPRESS and CONDENSE both cross the configured-TU/System-Request-TU alias
# boundary after STOP SYSTEM.  Enter each real SSP procedure and require its
# first procedure panel: the historical failure left the MAIN command input
# parked forever and never launched either real procedure.  STOP SYSTEM is
# typed the way autoinstall powers a volume down (test/gate_content.py,
# Operator.stop_system), so it does not depend on one release's console
# layout.
#
# The licensed SSP 7.5 volume also runs one command after a STOP SYSTEM that
# nobody helps along: console mode and SYS-5677 have to come up without
# another key.  The extra Enter above hides the failure where the console
# comes back as SUB CONSOLE and STOP SYSTEM never completes
# (As36WorkStation.cpp, deliverWorkStationControllerFunction).
set -eu
cd "$(dirname "$0")/.."
. test/gate-common.sh

run_maintenance_command() {
    command_name=$1
    port_base=$2
    S36_PORT_BASE=$port_base \
    S36_LIST_STATIONS=0 \
    S36_LIST_STATION=W1 \
    S36_LIST_STOP_SYSTEM=1 \
    S36_LIST_COMMAND=$command_name \
    S36_LIST_EXPECT_SCREEN="$command_name procedure is running" \
    S36_LIST_SETTLE=0.2 \
    S36_LIST_REJECT='CHECK [|storage protection' \
    "${PYTHON:-python3}" test/list-all-regression.py
}

run_maintenance_command COMPRESS 25100
run_maintenance_command CONDENSE 25120
if [ "$SIM36_VOLUME_RELEASE" = licensed ]; then
    export S36_LIST_STOP_UNPROMPTED=1
    run_maintenance_command CONDENSE 25140
fi
