### Changes
- Messages follow a written style (docs/messages.md): one short line naming the object and the problem, plus what to do. These messages are shorter now: the 27x132 screen warning, the terminal-type refusal, the disk image lock and size errors, the missing firmware error, the removed `security` setting, the panel-card checkpoint error, `panel press display`, `csp program`, the `diskette insert` and `tape` refusals (`REFUSED` became the command's name), and the `autoinstall` disk and finish messages.

### Testing
- New quick gate `message_style` checks every message in `src/` against the style guide. It fails on a new violation, and on a line of the existing-violations baseline (tools/message-baseline.txt) that no longer matches, so the baseline only shrinks.
