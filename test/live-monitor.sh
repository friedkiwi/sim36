#!/bin/sh
# The monitor stays usable while the machine runs: inspect, type into the
# console panel the guest is waiting on, and answer it, with no instruction-count guess
# anywhere.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$here"
. test/probe-common.sh
instantiate default-machine
out=$(cd "$here" && "$SIM36" -c "$TMP/default-machine.sim" -s test/live-monitor.sim 2>&1)


check "ipl returns to the prompt instead of owning it" \
      "execution: IPL started"
check "the monitor answers while the guest thread runs" \
      "machine running"
check "wait idle syncs on a condition, not an instruction count" \
      "wait: guest is idle after"
check "the attended SIGN ON panel reached the console" \
      "console: PUT 1,39 'SIGN ON"
check "the field table is readable while running" \
      "console: field  6,56 length   8"
check "typing into a running machine's field works" \
      "console: typed 'QSECOFR' at 6,56"
check "the operator response is submitted to the running guest" \
      "console: sent ENTER with 6,56='QSECOFR'"
check "stop leaves execution at a safe point" \
      "execution: stopped after"
# The running guest actually consumed the answer: it validated the date and
# repainted the panel.  Not an emulator-side echo - SYS-5519 is SSP's.
check "the running guest processes the answer and repaints" \
      "SYS-5519 Date or Time changed"

# Determinism yardsticks.  A clean attended IPL is 51522 instructions and
# answering the panel reaches 58441.  The machine has its default
# communications line 1, which replaces the lines 1 and 2 of the volume's
# hardware table.  Before wsopend gave the display output area back
# (nuxfreec), answering the panel reached 58508, because SVC 2C searched past
# the leaked areas; the IPL total is unchanged.  The IPL totals follow the
# lines alone: with lines 1 and 2 configured it is 51198, and with no line
# 51462 (measured before the work-space fix).  With the
# lines' presence bits filed in 0820..0822 and 086E/086F, SSP's #MSTWA builds
# their line-table entries; before that the totals were 51458/58444 (clearing
# just those bits at `ipl pause` gives them back).  The totals 71796/78784 came from a
# stale console completion: SVC 43 with Q bit 7 left its element on the IPL
# task's complete queue, and #MSSC's idle wait later took it and ran the
# console handlers.  Q bit 7 now makes the call wait on its own event and
# take the element back (nusvc c18e4834), as the machine does.  Earlier
# totals included #CTEI and FETDP runs caused by treating every successful
# return-ACE task as an error termination, which also left SYS-1887 entries
# in HISTORY.  Both numbers are deterministic for this guest input and are
# preserved by bare `ipl` plus explicit `wait idle` synchronization.
check "asynchronous IPL follows the clean deterministic stream" \
      "wait: guest is idle after 51522 instruction(s)"
check "answering the panel follows the clean deterministic stream" \
      "wait: guest is idle after 58441 instruction(s)"
check "and stops for the pinned reason" \
      "nudspchA's no-task exit (c180e04c)"

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
