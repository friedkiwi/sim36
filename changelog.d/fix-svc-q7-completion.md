### Fixes
- SSP Release 2 (5727-SS1 R2) no longer stops with a level 5 storage protection check in `#CPRT` right after the IPL SIGN ON panel. The disk IPL now reaches the MAIN menu without a workaround.
- A device request (SVC 40 to 4B) with Q bit 7 set ("wait on this event") now waits for its own completion and takes its completion element back. Before, the element stayed on the task's complete event queue, and a later multiple-event wait could take a stale disk or console completion as its event. SSP Release 2 collected more than 400 such elements during IPL. Release 3 failed in `#CPRT` the same way. Release 5's generation sign-on panel was repainted three extra times, because its wait took stale console Put completions.
- A multiple-event wait now treats a device request's translated IOB as a candidate only if the IOB was marked for multiple wait when the request was issued. Before, the waiting program's own address map was used to look at that byte, so an unrelated byte could make an old element match.

### Changes
- The SSP 7.5 attended IPL now idles at the SIGN ON panel after 51458 instructions, and answering the panel idles after 58444. Before, the IPL also woke the console handler for a stale console completion, which raised the counts to 71796 and 78784.
- Snapshot files are now version 27, because the ACE provenance record also stores whether the mask is a device request's issue-time copy. Version 26 files are refused.

### Testing
- New doctest cases cover the Q bit 7 wait on a device request and the issue-time multiple-wait rule for translated device IOBs. The `live_monitor` and `snapshot` gates expect the new instruction counts.
