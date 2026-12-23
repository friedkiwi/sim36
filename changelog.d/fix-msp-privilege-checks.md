### Fixes
- A program that is not privileged can no longer use the instructions IBM
  reserves for privileged programs: `LPMR`, and `A`, `LA`, `L`, `ST` and `S`
  on the PACT registers (Q-bytes A0 to A3). SIM/36 ends that task and carries on
  with the next one. Until now `LPMR` stopped the whole machine and the others ran.
- `LPMR` with a Q-byte other than 00 or 80 is handled as an unassigned op code
  instead of stopping the machine.
