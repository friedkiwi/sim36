#!/bin/sh
# The created diskette is usable by SSP: IPL the volume with a diskette that
# `create diskette0` made and let INIT rename it.
set -eu
cd "$(dirname "$0")/.."
. test/gate-common.sh
"${PYTHON:-python3}" test/create-media.py --volume
