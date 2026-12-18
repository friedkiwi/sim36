#!/bin/sh
# Print the master configuration record from CNFIGSSP on W1 with the shipped
# PB-printer topology and require the whole report to reach the printer:
# the report text, its closing form feed and the spool writer's own end of
# entry.  This covers the print open through SPALC/SPQMG (a translated
# assign that grows the job region), the resident print-put routine, the
# deferred printer completion the spool writer waits for, and the writer's
# general-post event handling at end of job.
#
# The system printer is at 0.1 in the shipped topology, which SSP 7.5 and
# the r3, r4 and r5.1 autoinstall volumes configure; the r5 fixture moved it
# to 1.0 to make room for displays (test/autoinstall-volume-setup.py), so on
# r5 the machine has its printer there.
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh
case $SIM36_VOLUME_RELEASE in
  r5) config=printer-1-0-machine.sim.in; printer=1.0 ;;
  *)  config=default-printer-machine.sim.in; printer=0.1 ;;
esac

S36_PORT_BASE=23800 \
S36_LIST_CONFIG=$config \
S36_LIST_STATIONS='0' \
S36_LIST_COMMAND='CNFIGSSP' \
S36_LIST_STATION='W1' \
S36_LIST_EXPECT_SCREEN='CONFIGURATION' \
S36_LIST_CNFIG_PRINT=1 \
S36_LIST_EXPECT_PRINTER_DRAIN=$printer \
S36_LIST_EXPECT_PRINTER_TEXT='S/36 CONFIGURATION' \
S36_LIST_SETTLE=1 \
S36_LIST_TIMEOUT=240 \
S36_LIST_DRAIN_TIMEOUT=120 \
"${PYTHON:-python3}" test/list-all-regression.py
