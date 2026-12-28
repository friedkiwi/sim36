#!/bin/sh
# SVC 0B, Post Action Controller Status Word, as a queue-and-drain model.
#
# The SVC handler forks on the inline mask: 0x79 is a guest bit, everything
# else goes through the set-action routine, which test-and-sets a status bit
# and queues a set-action request that the host action scheduler runs later
# through the set-action executor.  The SVC returns for EVERY mask; the A/36
# host never fails it.  What is asserted here:
#
#   - no mask stops the machine at the SVC any more (the old model refused
#     0x01/0x17/0x19/0x1B/0x6B/default with "SVC not serviced");
#   - the modelled arms (0x79 guest bit, 0x11/0x65 dispatcher, 0x2D device-status
#     survey) trace exactly what they traced before, and 0x2D's consumer
#     (exit -> display check -> task-status post) runs: with no staged message-waiting
#     command it only releases the 08B2 lock and posts 2000;
#   - 0x29 is dispatched as 0x2D and labelled an EMULATOR DECISION;
#   - the unmodelled arms are recorded as UNDISCHARGED with the issuing IAR;
#   - the machine stops only at the dispatcher's no-task exit, and THAT stop lists
#     the undischarged posts, mask / routine / count / last IAR;
#   - the `show actions` monitor command prints the same coverage.
#
#
set -e
cd "$(dirname "$0")/.."
. test/gate-common.sh

end=$("${PYTHON:-python3}" test/build-action-vectors.py "$TMP/code.bin")


cat > "$TMP/run.sim" <<EOF
do $ROOT/test/advanced36-nolisten.sim
attach disk0 $SIM36_VOLUME overlay
ipl pause
load main $TMP/code.bin 1000
trace csp
set iar 1000
show actions
step 12
show actions
step 1
show cpu
show actions
quit
EOF

out=$("$SIM36" -s "$TMP/run.sim" 2>&1)
[ -n "$VERBOSE" ] && echo "$out"

checknot() {
  if echo "$out" | grep -qF "$2"; then
    echo "  $1 FAIL  (must not appear: $2)"; fail=$((fail + 1))
  else
    echo "  $1 PASS"; pass=$((pass + 1))
  fi
}

# --- before anything is posted ----------------------------------------------
check "--  empty report before the first post   " 'no SVC 0B post has been issued'

# --- the SVC never refuses ---------------------------------------------------
checknot "0B  no mask is refused at the SVC        " 'SVC not serviced'
checknot "0B  ...and none returns false            " 'handler returned false'

# --- the modelled arms, traced as before ------------------------------------
check "79  guest 08B4 bit 5                      " 'SVC 0B: mask 79 -> guest 08B4 |= 04'
check "11  posts the dispatcher                " 'SVC 0B: mask 11 posts the dispatcher; the post-SVC dispatch check honours it'
check "65  posts the dispatcher                " 'SVC 0B: mask 65 posts the dispatcher; the post-SVC dispatch check honours it'
check "2D  device-status survey                 " 'SVC 0B: mask 2D schedules the work-station device-status survey through a set-action request'
check "2D  ...survey runs                        " 'SVC 0B mask 2D: work-station entry scan survey'
check "2D  display check finds nothing staged     " "SVC 0B mask 2D: the exit's display check finds no display unit block on QH50 with a staged message-waiting command"
check "2D  task-status post posts 2000            " 'SVC 0B mask 2D display check -> controller send -> task-status post: guest 08B2'

# --- set action: the queue, then the drain ----------------------------------
check "11  queues a set-action request           " 'SVC 0B: mask 11 -> the set-action routine sets a bit in action status word 0 and queues a set-action request (11) via the new-work signal'
check "65  ...in the high word for mask >= 40    " 'SVC 0B: mask 65 -> the set-action routine sets a bit in action status word 1 and queues a set-action request (65) via the new-work signal'

# --- R3's 29 is 2D, and says it is a decision ------------------------------
check "29  dispatched as 2D                      " "SVC 0B: mask 29 is SSP R3's equate of 7.5's 2D"
check "29  ...labelled EMULATOR DECISION         " 'EMULATOR DECISION beyond the A/36 host: dispatched as 2D'

# --- the unmodelled arms are recorded, not run ------------------------------
check "01  timer handler undischarged           " 'SVC 0B: mask 01 names the timer interrupt handler, a host action-scheduler routine this emulator does not model; the post is recorded as UNDISCHARGED (issued at IAR 1014'
check "17  work-station entry undischarged     " 'SVC 0B: mask 17 names the work-station entry,'
check "19  work-station entry undischarged     " 'SVC 0B: mask 19 names the work-station entry,'
check "1B  error stop (4F) undischarged      " 'SVC 0B: mask 1B names the error stop (code 4F),'
check "6B  program load undischarged             " 'SVC 0B: mask 6B names the deferred program load,'
check "33  default arm undischarged              " "SVC 0B: mask 33 names the error stop (the set-action executor's default arm),"
# 0x01 is posted twice; the second post is a new set-action request because the drain
# ran (and cleared the bit) inside the first SVC.  Counted, not coalesced.
check "01  second post counted                   " 'task 0F00, SVC 0B; 2 seen, 2 undischarged'

# --- the report after twelve posts -------------------------------------------
check "--  status words are clear after drain    " 'word 0 (mask < 40) = 0000000000000000, word 1 (mask >= 40) = 0000000000000000; 0 set-action request(s) queued'
check "--  79 is a guest bit, discharged         " '79      1         0          1            0     1000      0F00'
check "--  2D discharged                         " '2D      1         0          1            0     100C      0F00  the work-station device-status survey'
check "--  29 reported as the R3 equate          " '29      1         0          1            0     1010      0F00  2D (R3 equate) the work-station device-status survey'
check "--  01 seen twice, undischarged twice     " '01      2         0          0            2     102C      0F00  the timer interrupt handler'
check "--  6B undischarged, high word            " '6B      1         0          0            1     1024      0F00  the deferred program load'

# --- the stop: only at the no-task exit, and it names the posts --------------
check "1E  the wait reaches the no-task exit     " "SVC 1E: task block 0F00 waits on TB_STAT2 02 and no task is ready - the dispatcher's no-task exit; undischarged SVC 0B action posts:"
check "1E  ...listing 01 with count and IAR      " ' 01 the timer interrupt handler x2 (last IAR 102C'
check "1E  ...and 17                             " ' 17 the work-station entry x1 (last IAR 1018'
check "1E  ...and 6B                             " ' 6B the deferred program load x1 (last IAR 1024'
check "1E  ...and the default arm                " " 33 the error stop (the set-action executor's default arm) x1 (last IAR 1028"
check "1E  the trace carries the coverage too    " 'SVC 1E: no task is ready; SVC 0B action-controller coverage at the no-task exit:'
# The MSP is parked past the SVC 1E, where the IPL task would resume if posted.
check "1E  the machine stopped past the SVC 1E   " "IAR $end"
check "--  79 is not a set-action executor arm   " '79      1         0          1            0     1000      0F00  guest 0x08B4 bit 5 (inline in the SVC handler, no set-action request)'

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
