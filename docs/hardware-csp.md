# A hardware CSP in SIM/36: audit of the surfaces it touches

SIM/36 has one control storage processor (CSP) today, the native
`As36ControlStorageProcessor`. It serves SSP's supervisor calls directly, the
way the Advanced/36 host does. SIM/36 was designed so that a second CSP, one
that runs IBM's real CSP microcode, could sit beside it. This document
re-checks that design against what the CSP research has found since. For each
place where the two CSPs would meet shared code, it gives:

- what SIM/36 assumes today, with `file:line`;
- what the research establishes, with a confidence grade and the research rule
  id;
- a verdict.

The tree audited is `feature/hardware-csp` at `5b602ce`. Nothing here changes
code. Findings that are wrong for the As36 path too are listed in
[§13](#13-probable-bugs-in-todays-as36-path) and go to `main` separately.

Contents:

1. [Assumptions that turned out wrong](#1-assumptions-that-turned-out-wrong)
2. [How to read this document](#2-how-to-read-this-document)
3. [Machine state: main storage, ATRs, PACT](#3-machine-state-main-storage-atrs-pact)
4. [The MSP register file](#4-the-msp-register-file)
5. [The main storage processor](#5-the-main-storage-processor)
6. [The CSP interface and its comments](#6-the-csp-interface-and-its-comments)
7. [Configuration: models, CSP types, IPL source](#7-configuration-models-csp-types-ipl-source)
8. [Time](#8-time)
9. [Devices](#9-devices)
10. [Checkpoints](#10-checkpoints)
11. [Models](#11-models)
12. [Proposed seams and names](#12-proposed-seams-and-names)
13. [Probable bugs in today's As36 path](#13-probable-bugs-in-todays-as36-path)
14. [Open questions](#14-open-questions)

## 1. Assumptions that turned out wrong

The rows are the assumptions that the research contradicts or narrows. Most
are harmless for As36, because As36 never presents the hardware interface
they describe. Rows marked **bug** are wrong for As36 as well. The detail and
the evidence are in the section named in the last column.

| # | SIM/36 assumes | Where | The research says | Grade | Verdict | § |
|---|---|---|---|---|---|---|
| W1 | PMR bit 0 (mask 80) **on** means task dispatching is **enabled**; a reset machine cannot switch tasks | `MspRegisters.h:55,69`; `As36Dispatch.cpp:170-180` | bit 0 on means dispatching **disabled** (SA21-9436-5 1-29 PMR table; SY31-9035 10-568) | VERIFIED | **bug** | 4.3 |
| W2 | The MSP can be preempted after any BC or JC, taken or not, after TBN, TBF, LA, LPMR, SVC and XFER | `MainStorageProcessor.cpp:423-449,503,880,1064,1072,1087` | soft stop happens only after an instruction that **loaded the IAR** (a taken branch or jump, or L, LA, A or S with an IAR selector), and not when the next instruction is an SVC (C-06; MSP track L6) | INFERRED | **bug** (probable) | 5.2 |
| W3 | An ATR has a 13-bit frame; it is invalid when any of bits E000 is on; SSP protects with FFFF | `MachineState.h:48-55` | SA21-9436-5 1-30: an ATR holds **9 bits**, 0000-01FE address pages, FFFF is stored as **1FF, which protects**. Research spec 03 R-07b reads a 13-bit frame for the 5360 from SY31-9035 10-670. The width is per family | VERIFIED (9 bits, 1FF) / OPEN (per-family width) | generalise | 3.1 |
| W4 | The MSP always translates through task group 0 (C0-DF); `kAtrTaskGroup1` is never used | `MachineState.h:62-63`; `MainStorageProcessor.cpp:305,338,535` | SB1 bit 40 selects task group 1 (80-9F) for the MSP's own accesses | INFERRED | generalise | 3.2 |
| W5 | 128 ATRs in one array; the PACT bytes are separate fields, and `atr[0x20..0x27]` is storage nobody names | `MachineState.h:44-46`; `MspRegisters.h:46-52` | one CSP-visible register space 000-1FF: A0-A7 **are** the PACT bytes; 100-17F are I/O groups 2-5 when SB7 04 is on; 100-1FF fold onto 00-FF when it is off | VERIFIED (map) / INFERRED (fold) | generalise | 3.2 |
| W6 | A PSR load from the CSP (WMPR) takes only bits 5 and 7 | `MspRegisters.h:34-36`, `MspRegisters.cpp:27-34` | it loads 20/10/08 as given and normalises 04/02/01 on bits 01 and 02; bits 80/40 read 0 (R-09) | VERIFIED | **bug** (latent: no caller) | 4.1 |
| W7 | Reset leaves the PSR at 00 | `MspRegisters.cpp:64` | reset MSP and system reset set the PSR to 01 (R-09a) | VERIFIED | **bug** (latent) | 4.1 |
| W8 | CMR bit 01 and PCSP bit 80 are two stored bits kept equal by one setter | `MspRegisters.h:52,67,83-84` | they are one bit (R-08) | VERIFIED | generalise | 4.2 |
| W9 | (nothing) The CSP's own translated main storage access is not modelled | — | CMR bits 06 pick the ATR group: code 0 → C0, 1 → E0 (INFERRED), 2 → A0, 3 → 80 (ASSUMED). A translated cycle steal takes its group from the attachment (IOCL E bit 40: on → A0, off → E0), not from the CMR (M-02, SO-21) | INFERRED / ASSUMED | generalise (new) | 3.3 |
| W10 | A device buffer address is 24 bits, real unless bit 800000 is on, and then translated through task group 0 or the issuing request block's map | `MachineState.h:133-159`, `MachineState.cpp:145-222` | attachments cycle-steal through the **I/O** ATRs only (M-04); the IOCH microcode loads them per transfer | VERIFIED (I/O ATRs) / INFERRED (group choice) | As36-only | 3.4 |
| W11 | SVC, storage protection, invalid op code and F5 are synchronous calls from `step()` into the CSP, which returns "serviced" or "stop" | `MainStorageProcessor.cpp:227,362,501,881` | the MSP stops itself, sets SB2 (and SB4/SB5), raises CSP level 5 and waits; the CSP reads the cause and restarts it (I-01, I-03, C-03) | INFERRED | generalise | 5.1 |
| W12 | F5 is an Advanced/36 language assist; FC is always an SVC | `IControlStorageProcessor.h:101-111`; `InstructionSet.h:50-59` | on the S/36 both are microcode decisions: the level-5 handler takes F4 as an SVC, FC as an SVC only when a nucleus flag is set, F5 as an assist, FE by backing the IAR up 2, anything else as an error (I-03) | INFERRED | As36-only (generalise the seam) | 5.4 |
| W13 | An unprivileged LPMR, or LPMR with Q other than 00/80, stops the machine | `MainStorageProcessor.cpp:1041-1057` | a storage exception (SB5 01) or invalid op code: level 5, and the nucleus ends the task; the machine runs on | VERIFIED (SB5 01) / INFERRED (outcome) | **bug** (probable, low impact) | 5.3 |
| W14 | L and LA with Q A0-A3 load a PACT byte in any mode | `MainStorageProcessor.cpp:912-987` | loading a PACT register is privileged: SB5 01 names "PACT load when not privileged" | VERIFIED (SY31-9035 10-560) / INFERRED (L6) | **bug** (probable, low impact) | 5.3 |
| W15 | The MSP has no status bytes, CCR, ACR or BMR; no address compare, no step mode | `MspRegisters.h` | SB0-SB8, CCR, ACR0-2, BMR, the LSR copies 60-7F; reset values per card generation (SB0 2B and SB2 08 before Stage 3, SB0 60 and SB6 14 on Stage 3) | VERIFIED / INFERRED | generalise (new) | 4.4 |
| W16 | Machine time is the host's monotonic clock; no device posts to `Scheduler`; `MachineState::cycles` never moves | `GuestClock.h:3-10`; `Scheduler.h:1-8`; `MachineState.h:73-76` | one deterministic clock in instruction units drives the 8-ms timer, the I/O clocks and every device completion (spec 00 §5; TM-10) | INFERRED (ratio) / ASSUMED (absolute) | generalise | 8 |
| W17 | `Scheduler` events are closures | `Scheduler.h:19-24` | a hardware CSP always has events pending (the timer at least), so they must be checkpointable data, not closures | design | generalise | 8, 10 |
| W18 | The attachment map at 0E00 is the model's selectors, the identity byte and the disk record's selectors | `ModelTable.h:54-60`; `As36ControlStorageProcessor.cpp:448-466` | `$IPL` marks every non-zero selector of every UDT record (B-30) | INFERRED (two sources) | As36-only | 7.1 |
| W19 | The panel's IPL source selection is the low byte of direct area word 1074 | `IplSourceTable.h:1-15` | word 1074 is control storage 4032, a software re-IPL request word that the service processor presets to 0000 at power-on; the panel's IPL kind and option reach the ROS by processor sense 5, 7 and 9 | INFERRED | As36-only | 7.3 |
| W20 | Stage A (bring up the CSP) and stage B (IPL the MSP) are two host actions | `IControlStorageProcessor.h:70-78` | one continuous CSP run; the first MSP start is a fast task load done by the nucleus dispatcher, long after `$IPL` (B-31, C-02, C-02a) | INFERRED (executed) | generalise | 6.1 |
| W21 | A checkpoint is the MSP registers, 128 ATRs and the As36 record | `MachineSnapshot.h:87-108` | add control storage, the CSP registers by level, latches, status bytes, attachment state, pending events | design | generalise | 10 |
| W22 | The IPL task's request block sits at 0E00, under the attachment map | `As36ControlStorageProcessor.h:89,316`; `docs/microcode.md` | on a 5362 R4 the first request block is at 21E0 under the task block at 0F00 | INFERRED (executed) | As36-only | 6.1 |

What held up, and needs no change:

- The request block layout **is** the hardware's fast task save area
  (`ActionControlElement.h:85-113`; research C-02a, INFERRED from two
  sources). Every field SIM/36 names is where the fast task load and save
  put it.
- The PMR translate bits are bit 80 of PXR1, PIAR, PXR2 and PDIR, written
  through either side (`MspRegisters.h:54-65`; R-07, VERIFIED).
- The ATR group addresses 80/A0-A7/A8/C0/E0 (`MachineState.h:57-63`;
  research spec 03 §3.3, VERIFIED).
- PACT concatenation with the low seven bits (`MachineState.h:65-70`,
  `MachineState.cpp:119-127`; R-07a, VERIFIED).
- The 2-byte register pairs high byte first, rightmost-byte addressing of
  MSP operands (research M-05).
- Phase 1 at 1000 from sector 8191, the task block at 0F00, an untranslated
  first start, the task table at control storage 42A0-42C4 (§6.2).
- The identity bytes 8E/8C/8F/8B/8D (`ModelTable.cpp`; research spec 06 §2,
  VERIFIED).
- The MSP begins stopped and only the CSP starts it (research spec 02 §11).

## 2. How to read this document

**Grades** follow the research's evidence classes, folded into four words:

| Grade | Meaning |
|---|---|
| VERIFIED | an IBM page for this processor, or an IBM self-test that passes only under this rule |
| INFERRED | from IBM code or from executing it. "Two sources" marks a rule two independent programs, families or a program and a page agree on |
| ASSUMED | a working value that no source decides; an implementation needs one |
| OPEN | no rule yet; the evidence that would settle it is named |

**Verdicts:**

| Verdict | Meaning |
|---|---|
| keep | true of the hardware as well; leave it |
| generalise | right for As36, but a hardware CSP needs a wider type or a seam; change the shape, not the As36 behaviour |
| As36-only | an Advanced/36 or native-CSP convention; it stays inside the As36 classes and out of shared code |
| bug | wrong today, for As36 too |

**Rule ids** (B-01, C-02b, M-02, P-24, SO-21 ...) are the research's own
identifiers for its CSP emulator specification: spec 00 architecture, 01 the
CSP instruction set, 02 processor state, 03 the MSP as the CSP sees it,
04 bootstrap, 05 and `devices/` the attachments, 06 models. "Track L6" is the
research's MSP-semantics pass, which ran IBM's MSP diagnostics (DIAG21,
DIAG24, DIAG41 and the 536x microcode diskettes) on a small MSP model.

**Manuals** are cited by number and page: SA21-9436-5 (*System/36 Functions
Reference*), SY31-9035 (*Processor and Channel, Stage 3, Maintenance*),
SY31-9027 and SY31-9055 (reference code books). Hex throughout. Control
storage (CS) addresses are 16-bit word addresses; main storage (MS) addresses
are byte addresses. Bits use IBM numbering where a bit number is given (bit 0
is the most significant); masks are written in hex.

Nothing in this document reproduces IBM code. Behaviour is described in our
own words; register names, bit values and addresses of architected state are
the hardware's.
