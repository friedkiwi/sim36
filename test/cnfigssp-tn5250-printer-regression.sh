#!/bin/sh
# CNFIGSSP's master-configuration print to a TN5250 printer whose client came
# into session before the IPL ran: the machine is IPLed paused (`ipl pause`,
# which walks the work-station list before instruction 1), the printer client
# connects, and only then does the IPL execute.  A printer present when SSP
# reads the configuration must be in that Read Current Configuration
# (command 82) like a console or file printer.  When it was left out, SSP
# never learned of it and CNFIGSSP answered "SYSTEM PRINTER does not exist on
# system".  The report must reach the client, closed by its form feed.
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

S36_PORT_BASE=23900 \
S36_LIST_CONFIG='default-tn5250-printer-machine.sim.in' \
S36_LIST_PRINTER_CLIENT='0.1' \
S36_LIST_PRINTER_CLIENT_AT='paused' \
S36_LIST_STATIONS='0' \
S36_LIST_COMMAND='CNFIGSSP' \
S36_LIST_STATION='W1' \
S36_LIST_EXPECT_SCREEN='CONFIGURATION' \
S36_LIST_CNFIG_PRINT=1 \
S36_LIST_EXPECT_PRINTER_DRAIN='0.1' \
S36_LIST_EXPECT_PRINTER_TEXT='S/36 CONFIGURATION' \
S36_LIST_SETTLE=1 \
S36_LIST_TIMEOUT=240 \
S36_LIST_DRAIN_TIMEOUT=120 \
"${PYTHON:-python3}" test/list-all-regression.py
