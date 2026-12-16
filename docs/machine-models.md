# Machine models

SIM/36 can present itself to SSP as any System/36 machine type. You choose
the type with one setting:

```text
set machine model <name>
show machine
```

`show machine` prints the selected model, every value it presents to the
guest, and the list of models. `save config` writes the model, and snapshots
store it.

Set the model before `ipl`, as you would any other machine setting. The model
replaces earlier `poke 0850 ..` and `poke 08BD ..` workarounds. No release we
hold needs a poke.

## The models

| Name | Machine | Identity (0850, 08BD) | Hosted M36 (08E0 bit 80) | Microcode volumes SSP asks for | Diskette |
|---|---|---|---|---|---|
| `advanced36` (default) | AS/400 Advanced/36 (an M36 under OS/400) | 89 | yes | none (no CSP microcode) | host 9331 |
| `9402-236` (`236`) | AS/400 Advanced 36 9402 Model 236 | 89 | yes | none | host 9331 |
| `9402-436` (`436`) | AS/400 Advanced 36 9402 Model 436 | 89 | yes | none | host 9331 |
| `5360` (`5360-s1`, `5360-s2`, `5360-d`) | IBM 5360, before Stage 3 | 8E | no | DSKT21, DSKT22, DSKT24 (R3: DSKT24) | 8-inch |
| `5360-s3` | IBM 5360, Stage 3 | 8C | no | DSKT41, DSKT42, DSKT44 (R4: DSKT41-43) | 8-inch |
| `5362` | IBM 5362 | 8F | no | DSKT01, DSKT02, DSKT03 | 8-inch |
| `5363` | IBM 5363 | 8B | no | DSKT61, DSKT62 | 5.25-inch |
| `5364` | IBM 5364 | 8D | no | DSKT11, DSKT12 | 5.25-inch |

What each column means to the guest:

- **Identity.** This is the first customize byte of the system entry in the unit
  definition table. The IPL copies it to guest 0x0850 and 0x08BD. SSP reads
  both to tell machine types apart. The most visible effect is which functional
  microcode volume generation asks for. SSP 5.1 (5727-SS6) refuses to run on
  any identity other than 8B or 8D. SSP 7.5 treats 89 as an Advanced/36.
- **Product feature numbers.** The identity also decides which product
  feature numbers SSP's product installation offers. CNFIGSSP's installer
  procedure branches on position 236 of the local data area (`?L'236,1'?`).
  That position is local data, not low storage; SSP fills it in from the
  machine type. We have only seen it work this way on a 5364 identity:
  - a 5364 is offered the 5727-SS6 features, such as 6047 Base
    Communications and 6144 Tape support;
  - a 5360 or 5362 is offered the 5727-SS1 features, such as 6001.

  Pick the model that matches your product media.
- **Hosted M36.** On an Advanced/36 the IPL sets guest 0x08E0 bit 0x80. SSP 7.5
  tests this bit to decide whether to use the OS/400 integration services.
  The bit is clear on a System/36 system unit.
- **Host processor.** Only an Advanced/36 has a host. It describes the host at
  0x08E2..0x08E7 and 0x0A88..0x0A8A:
  - `advanced36` gives model `150` with feature `2270`, as measured on a
    9401-150.
  - `9402-236` gives `236` with feature `2100`.
  - `9402-436` gives `436` with feature `2102`.

  Selecting a model installs these values. A later `set machine host-model`,
  `host-processor-feature` or `host-processor-model` overrides them. On the
  System/36 models none of these bytes is written.

The 5360 model letter (A, B, C, D) gives the base main storage, not the
processor, so `5360-d` is the same machine type as `5360`. The Stage 3
processor is a separate entry because SSP gives it its own identity.

Identity `8A` is also tested by SSP 5.1 and SSP 7.5. No manual or medium we
hold says which machine it belongs to, so no model presents it.

## Which model for which release

| Release | Model | What you get |
|---|---|---|
| SSP 7.5 (Advanced/36) | `advanced36` (default), `9402-236` or `9402-436` | Unchanged. An installed 7.5 volume carries IBM's own unit definition table with 89, and that table always wins. |
| SSP 5.1 (5727-SS6, 5.25-inch, 5363/5364 media) | `5364` (or `5363`) | Generation asks for DSKT12 (5364) or DSKT61/62 (5363). With the default `advanced36`, SSP 5.1 stops with SVC 22 MIC 00EF (SYS-0239 Invalid SSP). |
| SSP R5.0 and R5.1 (5727-SS1, 8-inch) | `5362` with the 5362 set (DSKT01-03), or `5360` / `5360-s3` with a 5360 set | Generation asks for the microcode volume of the selected machine. |
| SSP R4 (8-inch) | `5362` with DSKT01-03; `5360` with DSKT21/22/24 | As above. |
| SSP R3 (8-inch) | `5362` for DSKT02; `5360` for DSKT24 | As above. Any other identity asks for DSKT12. |
| SSP R1 and R2 | any (the default is fine) | R1 has no identity test. R2 only uses it to choose panel defaults. |

Linking the functional microcode still fails with `SYS-3913` on every
release. The virtual control storage processor does not load the microcode.
That is a separate piece of work, and the model does not change it. Except on
SSP 5.1, answering `N` to "Load functional microcode?" skips the step.

How the generation ends also depends on the machine, as SSP itself decides.
As a `5364`, SSP restarts the machine: "IPL initialization in process -
please standby." As a `5360` or `5362`, or as `advanced36`, it shows "SSP
generation complete, MSIPL from disk required." and waits for you. SSP keeps
repainting that panel until you IPL from disk (`set machine ipl-source disk`,
then `ipl`), as an operator would press Load on the front panel of a real
system unit.

## Volumes and the unit definition table

The power-on writes a unit definition table to a blank volume (sectors 26 and
up, and their mirror). It writes the selected model's identity into that table.

When a volume already holds a table that SIM/36 wrote, the power-on rewrites
its identity to match the current model. A volume generated as a `5364` and
then started as `advanced36` therefore presents 89. **Start a volume with the
model it was generated for.**

A table written by IBM, such as the one on an Advanced/36 volume, is never
changed. Its identity applies whatever model you select. The hosted-M36 bit
and the host processor bytes still follow the model.

## Evidence

Every identity value was read from SSP's own code. Each entry in
`src/Configuration/ModelTable.cpp` cites the module and offset it comes from:

- the functional-microcode select in R3, R4, R5 and 5.1 `MSPID`;
- the SSP 5.1 entry test in `MSPID` and `#MSNIP`;
- SSP 7.5's tests of 0x08BD;
- the Advanced/36 power-on, which copies a constant system-entry template;
- *AS/400 Advanced 36 Planning and Reference Handbook*, SA21-9656, for the
  9402 processors.
