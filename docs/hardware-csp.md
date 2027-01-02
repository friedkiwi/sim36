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
15. [Running the cross-check](#15-running-the-cross-check)

## 1. Assumptions that turned out wrong

The rows are the assumptions that the research contradicts or narrows. Most
are harmless for As36, because As36 never presents the hardware interface
they describe. Rows marked **bug** are wrong for As36 as well. The detail and
the evidence are in the section named in the last column.

| # | SIM/36 assumes | Where | The research says | Grade | Verdict | § |
|---|---|---|---|---|---|---|
| W1 | PMR bit 0 (mask 80) **on** means task dispatching is **enabled**; a reset machine cannot switch tasks | `MspRegisters.h:55,69`; `As36Dispatch.cpp:170-180` | bit 0 on means dispatching **disabled** (SA21-9436-5 1-29 PMR table; SY31-9035 10-568) | VERIFIED | **bug**, fixed on main in #144 | 4.3 |
| W2 | The MSP can be preempted after any BC or JC, taken or not, after TBN, TBF, LA, LPMR, SVC and XFER | `MainStorageProcessor.cpp:423-449,503,880,1064,1072,1087` | soft stop happens only after an instruction that **loaded the IAR** (a taken branch or jump, or L, LA, A or S with an IAR selector), and not when the next instruction is an SVC (C-06; MSP track L6) | INFERRED | hardware mode: C-06; native: keep the Advanced/36 branch budget | 5.2 |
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

## 3. Machine state: main storage, ATRs, PACT

`src/Machine/MachineState.h/.cpp` hold main storage, the ATRs and the MSP
registers, and translate addresses for both processors. A hardware CSP keeps
using this object (research spec 00 §4 "reused"), so its address model has to
be the hardware's.

### 3.1 ATR width and masks

**SIM/36.** `MachineState.h:48-55`: `kAtrInvalidMask = E000` (bits 0-2, any
on is a storage exception), `kAtrPageFrameMask = 1FFF` ("the manual documents
nine bits and a 20-bit real address; the 5360 routes thirteen"),
`kAtrProtect = FFFF`. `MachineState.cpp:129-143` translates with the 13-bit
frame. The comment at `MachineState.h:44-45` says "each holds 9 bits; 0x1FF
marks the page protected", which the code does not do.

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| M-02, track L6 | An ATR holds 9 bits, read and written as 2 bytes. 0000-01FE address pages; FFFF is stored as 1FF, and 1FF protects the page (SA21-9436-5 1-30). The real address is the ATR's 9 bits with logical address bits 5-15. | VERIFIED |
| R-07b | SY31-9035 10-670 (the Stage 3 manual): an ATR with any of its top three bits on is invalid; the frame is the low 13 bits on the 5360. | VERIFIED (for the page it cites) |
| R-04 | IBM's 5364 service program masks every ATR it displays to 9 bits. | INFERRED |

The two rules disagree on the width, and both cite a page. They are not
reconciled: the 9-bit rule cannot reach all of a 2048K 5362 or a 7168K 5360
through translation, so either those machines have wider ATRs or their
storage above 1 MB is reached only by PACT concatenation. **OPEN** (§14).

**What it means.** For As36 the 13-bit frame is right: the Advanced/36
backing store is wider than 1 MB and As36 puts module frames there. A
hardware CSP needs a per-family ATR format: the width of the stored value, the
protect test (1FF after masking, or E000 bits), and what a CSP read returns
(the masked value). With 9 bits, a CSP that reads FFFF back gets 01FF; written
back, today's code would treat it as frame 1FF, not as protected. That cannot
happen on As36, which never reads an ATR back.

**Verdict: generalise.** Keep the As36 constants; add an ATR format object
chosen by the family (§11), used by `translate()`.

### 3.2 The ATR groups and the register space

**SIM/36.** `MachineState.h:44-63`: `atr[128]`; system address minus 80 is
the index; task group 1 at 80 (index 0), the PACT bytes at A0-A7, I/O ATRs
40-63 at A8, task group 0 at C0 (index 40), I/O 0-31 at E0. The PACT bytes are
fields of `MspRegisters` (`MspRegisters.h:46-52`), so `atr[0x20..0x27]` is
storage that no path names. `kAtrTaskGroup1` is defined and never used; the
MSP translates every fetch and operand through task group 0
(`MainStorageProcessor.cpp:305,338,535`), and so do the device paths
(`MachineState.cpp:151,183`).

**Research** (spec 03 §3.3, VERIFIED unless marked):

| System address | Contents |
|---|---|
| 80-9F | task ATRs, group 1 |
| A0 A1 A2 A3 | PACT PDIR, PXR1, PXR2, PIAR |
| A4 A5 | PACT PREG, PATR: the 64K section of the fast task switch's register and ATR save areas; no translate bit, always real |
| A6 | reserved |
| A7 | PCSP, the PACT of the CSP's own main storage accesses |
| A8-BF | I/O ATRs 40-63 (group 1) |
| C0-DF | task ATRs, group 0 |
| E0-FF | I/O ATRs 0-31 (group 0) |
| 100-17F | I/O ATR groups 2-5, reachable only while SB7 bit 04 is on (INFERRED, two sources) |

- R-12 (INFERRED): addresses 100-1FF fold onto 00-FF while SB7 04 is off.
  IBM's MSP test drivers depend on it.
- Track L6 (INFERRED from IBM's MSP diagnostics): **SB1 bit 40 selects task
  group 1** (80-9F) for the MSP's own accesses. SA21-9436-5 says only "64 ATRs
  for program level". SSP does not use it on the boots run so far: the first
  5362 start writes SB1 2A, without 40.

The group map SIM/36 has is right. The CMR code mapping {0: C0, 1: E0,
2: A0, 3: 80} is a different thing, the group the CSP's own accesses use; it
is in §3.3.

**Verdict: generalise.** The task group the MSP translates through becomes
state (from SB1 40), not the constant `kAtrTaskGroup0`. The ATR file becomes a
register file indexed by system address 80-17F with the PACT bytes inside it
(or a view that routes A0-A7 to `MspRegisters`), so a CSP access to any
address 80-FF reaches the right thing.

### 3.3 The CSP's own main storage accesses

**SIM/36.** None. `MachineState::resolve` (`MachineState.cpp:119-127`) is
general enough, but nothing calls it for the CSP.

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| M-01 | Every CSP main-storage access forms a 16-bit byte address. With PCSP (A7) bit 80 off, the real address is (PCSP & 7F) with the 16 bits: the CSP reaches 8 MB in 64K sections by rewriting A7. | VERIFIED |
| M-02 | With PCSP bit 80 on (the same bit as CMR 01), the access is translated: CMR bits 06 select the group, address bits 0-4 the ATR. Code 0 → C0 (task group 0), code 1 → E0 (I/O group 0): INFERRED, from executed 5362 and 5364 boots. Codes 2 → A0, 3 → 80: ASSUMED. | VERIFIED (mechanism) / INFERRED / ASSUMED |
| M-03, I-06 | A CSP access through a protected or invalid ATR is a storage exception to the CSP itself: SB4 01 and a **machine check**, not level 5. Which processor error byte bit it sets is OPEN. | VERIFIED / OPEN |
| M-04 | An access beyond installed storage sets SB4 10. | VERIFIED |
| M-05 | Main storage halfwords are big-endian. | INFERRED (two sources) |

**Verdict: generalise (new).** The existing `resolve(logical, pact, atrBase)`
is the right primitive. What is missing is the CMR-to-group table, which has
two ASSUMED entries and so belongs in one place with its grade, and a fault
path that reports to the CSP (a machine check), not to the MSP.

### 3.4 Device addresses and cycle steal

**SIM/36.** `MachineState.h:133-159`, `MachineState.cpp:145-222`. A device
path address (an IOB buffer, SVC 51's XR2) is 24 bits: real unless bit 800000
is on, then translated through task group 0, or through the issuing request
block's map table when As36 installs `deviceBufferResolver`.

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| M-04 | I/O cycle steals always translate, through I/O ATRs only. | VERIFIED (statement) |
| SO-21 | The group of a translated main-storage cycle steal follows the attachment's `IOCL E` bit 40: on → A0 (I/O group 1), off → E0 (I/O group 0). The same bit picks the address LSR. The CMR does not decide it: the 5362 and 5364 disk drivers use the same CMR value and different groups. | INFERRED (two executions, one rule) |
| CH-06 | The attachment names an interrupt-level work register (LSR) as its address register. Control storage addresses are word addresses (one per 2 bytes); main storage addresses are byte addresses. On Stage 3 these registers are CS FFE0-FFEF. Nothing moves while the CSP is on the machine-check level. | VERIFIED |
| P-06 | The data storage attachment's address LSR is 34 by default; a rule maps the `IOCL E` value to the LSR. | INFERRED |

On the hardware the IOCH microcode reads the IOB itself and loads the I/O
ATRs from the buffer's frames before it starts the transfer. The 24-bit
"bit 800000 = translated" field and the request-block map are how the
Advanced/36 presents an IOB to its host; the hardware never sees them.

**Verdict: As36-only** for `resolveGuest24`, `guest24Extents`,
`deviceBufferResolver` and the `*DeviceBuffer` helpers. Keep them where they
are, but out of any hardware path. `translatedExtents(logical, atrBase, ...)`
is reusable as is for a cycle steal through an I/O group. The hardware CSP
needs a cycle-steal entry that takes (address register value, control or main
storage, translated or real, group) from the attachment.

### 3.5 PACT A4, A5, A7 and the fast task switch

**SIM/36.** `MspRegisters.h:50-52` names A4 "fast task switch, MSP
registers", A5 "fast task switch, ATRs", A7 "main storage operations from
the CSP". Nothing reads or writes A4 or A5 except the dumps and the
checkpoint. The request block layout, `ActionControlElement.h:85-113`, is
what As36 saves and restores registers through (`As36LiveOwner.cpp:76-112`).

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| C-02 | Start MSP (`MPLF E,B`) starts at the IAR under PIAR and the PMR. With SB1 02 on, the MSP first loads its registers from PREG:PSREG (fast task load). | INFERRED (two sources) |
| C-02a | The save area is the SSP request block. PREG (A4):PSREG (LSR 7B:7A) addresses its **last** byte, rb+27. 2-byte fields are addressed by their rightmost byte. PDIR rb+07, PXR1 rb+09, PXR2 rb+0B, PIAR rb+0D, privilege rb+13 bit 01 (→ PMR 01), PSR rb+17, IAR rb+18:19, XR1 rb+1A:1B, XR2 rb+1C:1D, ARR rb+1E:1F, WR4-WR7 rb+20:27. The fast task save (SB1 08, on an MSP event stop) also stores OP, Q and R at rb+14, +15, +16. | INFERRED (two sources) |
| C-02b | The fast load then loads PSATR (LSR 79:78) from rb+0E:0F and loads 32 ATRs backwards: the 2-byte field whose rightmost byte is at PATR (A5):PSATR goes into the ATR named by the low byte of DIR (LSR 7C), then the next one down, to 7C − 31. DF names task group 0, 9F task group 1. PSATR keeps its value. Whether the fast save also stores ATRs is OPEN. | INFERRED |
| I-05 | A task switch writes A4 := the task's bank, PSREG := rb + 27, A5 := the ATR area's bank, and sets SB1 02. | INFERRED (two sources) for the load / INFERRED for the save |

SIM/36's request block constants match C-02a field for field: PDIR 07,
PXR1 09, PXR2 0B, PIAR 0D, inline bytes 10-12 (the nucleus writes these, not
the hardware), privilege 13, OP 14, Q 15, R 16, PSR 17, IAR 18, XR1 1A, XR2
1C, ARR 1E, WR4 20. (C-02a was checked against SIM/36's layout, so this is
agreement, not independent proof; the 5362 boot that starts the MSP at real
1000 from a request block at 21E0 is the independent part.) SIM/36 has
nothing at rb+0E:0F; As36 builds a task's ATRs from its own map table at
rb+40 instead.

**Verdict.** The C-02a layout: **keep**, and move it out of the As36 headers
into `Machine/` as the fast task save area, because the hardware path needs
it too. The fields past rb+27 (map count +28, program block +29, ATR stale
+2C, transfer flags +30, sentinel +31, translation handle +38, map table
+40): **As36-only**. A4/A5/PSREG/PSATR: **generalise**, they become live
inputs of an MSP fast task load and save.

## 4. The MSP register file

`src/Machine/MspRegisters.h/.cpp`. The research's register map is in research
spec 03 §3. The CSP addresses MSP registers by system address (000-1FF); the
MSP's own instructions select registers by Q byte. These are two namespaces
(R-11, VERIFIED): CSP 65:64 is the IAR, 69:68 XR1, 6B:6A XR2, 6D:6C ARR,
71:70-77:76 WR4-WR7, 40 the PSR, 3F the PMR, A0-A7 the PACT bytes. A 2-byte
access at *a* is the pair (*a*, *a*−1), high byte at the odd address (R-03,
VERIFIED); the ATRs, the PACTs, the CMR and the PMR are one register per
address (§18.4).

### 4.1 PSR loads

**SIM/36.**
- `loadPsr` / `normalisedPsr` (`MspRegisters.cpp:5-25`): bits 01, 02, 04
  are normalised (01 on forces 02 and 04 off; 01 and 02 off force 04 on; 02 on
  with 01 off forces 04 off); every other bit is stored as given.
- `loadPsrFromWmpr` (`MspRegisters.h:34-36`, `MspRegisters.cpp:27-34`):
  "only WMPR bits 5 and 7 participate". It keeps 20/10/08 from the old PSR and
  keys its rule on bit 04 instead of bit 02.
- `reset()` sets the PSR to 00 (`MspRegisters.cpp:64`).

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| R-09 | A CSP write to 40 loads 20 (binary overflow), 10 (test false) and 08 (decimal overflow) as given. Only the loaded 04 (high) and 01 (equal) take part in the condition: 01 on → 01 alone; 04 on with 01 off → 04, 02 off; both off → 02 (low). Bits 80/40 read 0. SY31-9035 10-650 PSR table, the row for a load from the CSP. Corrected in M3 (18.4): the first text had 02 and 04 swapped. | VERIFIED |
| R-09a | Reset MSP and system reset set the PSR to 01. | VERIFIED |

`loadPsr` is not the hardware rule for 00 and 06 (18.4); the CSP path now uses `loadCspPsr`, and `loadPsr` stays as the native model's rule. That cannot show on
As36, which only loads PSR bytes it has read. `loadPsrFromWmpr` is wrong in
both halves and has no caller outside its own unit test
(`tests/MachineStateTests.cpp:43-48`; research finding SF13). An MSP that
starts after `reset()` without a register load would run with PSR 00, which
the hardware cannot hold; As36 never does that, because the IPL request block
carries PSR 01 (`As36ControlStorageProcessor.cpp:759`).

**Verdict: bug (latent)** for both. Remove `loadPsrFromWmpr` and its test;
the CSP path is `loadPsr(v & 0x3F)`. Make `reset()` give 01.

### 4.2 PMR, CMR and PCSP

**SIM/36.** `MspRegisters.h:54-84`. PMR 80 "task dispatch", 10 PXR1, 08 PIAR,
04 PXR2, 02 PDIR, 01 not privileged. Bits 10-02 are projected from bit 80 of
the PACT bytes, so the PMR and PACT cannot disagree. The CMR is a plain byte;
`translatedAddressing()` reads CMR 01; `setTranslatedAddressing` writes CMR 01
and PCSP 80 together. Both are public fields, so any other writer
(`Machine.cpp:378-380` restores them separately) can make them disagree.

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| R-07 | PMR bits 10/08/04/02 are bit 80 of PXR1/PIAR/PXR2/PDIR; writing either side changes the other. PMR 80 and 01 are the PMR's own. | VERIFIED |
| spec 03 §3.1 | PMR 80 = dispatching **disabled**; 01 = not privileged; 40 and 20 do not exist (LPMR of FF reads back 9F). | VERIFIED |
| R-08 | CMR bit 01 is PCSP bit 80. | VERIFIED |
| spec 03 §3.1 | CMR bits 06: the ATR group for the CSP's translated accesses (§3.3). | VERIFIED (field) |
| R-06 | The Stage 3 CSP loads PCSP and the CMR with processor-load instructions instead of MSP register writes; both paths reach the same registers. | VERIFIED |

**Verdict.** PMR/PACT projection: **keep**. CMR/PCSP: **generalise**, store
the bit once (as the PMR already does) and give the CMR's group field an
accessor. PMR 80: see §4.3.

### 4.3 PMR bit 0: the polarity is the other way round

**SIM/36.** `MspRegisters.h:55,69`: `kPmrTaskDispatch = 0x80`,
`taskDispatchingEnabled()` is true when it is **on**. `As36Dispatch.cpp:170-180`
says why: "SA21-9436 3-33 gives the guest ... bit set means enabled, which
makes a reset machine disabled and unable to switch until SSP asks". The
choice was made because the LPMR page does not say which way round.

**Research.** SA21-9436-5 1-29, the PMR bit table, gives bit 0 as
"dispatching disabled" when on, and SY31-9035 10-568 agrees (research spec 03
§3.1, VERIFIED). SSP code fits that reading: SSP brackets a short critical
section, a call to the time-of-day transient with a copy of its answer, with
LPMR Q=80 of 80 before it and LPMR Q=80 of 00 after it. That is "disable,
then enable" under the manual's polarity, and "enable, then disable" under
SIM/36's.

**Consequence on As36.** After such a bracket As36 believes dispatching is
disabled until the next SVC that enables it (task wait and the others that
call `enableDispatching`), and `selectNextTask` (`As36Dispatch.cpp:178-188`)
then only runs the task queue header 37 names. While SSP believes dispatching
is disabled, As36 switches. A reset machine is enabled on the hardware and
disabled in As36. The gates pass today, presumably because As36's dispatch
choices rarely depend on it, but the switch is inverted.

**Verdict: bug.** Flip the polarity (`dispatchingDisabled()`), and rerun the
volume gates. The note at `As36Dispatch.cpp:649-651` (SVC 17 wants switching
disabled) then reads the right way round as well.

### 4.4 What is missing: status bytes, compare, step

**SIM/36.** `MspRegisters` has the IAR, ARR, XR1, XR2, WR0-WR7, PSR, the PACT
bytes, the PMR and the CMR. The operand addresses live in the processor
(`MainStorageProcessor.h:186`). There are no status bytes, no CCR/ACR/BMR, no
LSR copies of OP/Q/R, no stop latch, and only one stop request (`softstop()`,
`MainStorageProcessor.h:87`, which nothing calls).

**Research: the registers** (spec 03 §3.1-3.4; VERIFIED unless marked):

| Address | Register | What a hardware CSP needs from it |
|---|---|---|
| 38 | CCR | high nibble: address-compare condition (80 logical; 40/20/10 inhibit compare on operand, fetch, CSP access: INFERRED, L6); low nibble: storage size (SA21-9436-5 1-30) |
| 39-3B | ACR0-2 | the compare address, high byte at 3B |
| 3C | BMR | always 00 |
| 3E, 3F, 40 | CMR, PMR, PSR | §4.1, §4.2 |
| 41 read | SB0 | 80 fast task operation in progress; 0F sequencers. Reset value **2B** before Stage 3, **60** on Stage 3 (INFERRED, two sources: exact compares in IBM's MSP diagnostics, SY31-9035 10-554). A fast save sets 80, then ends in alternate mode 3E before Stage 3 (INFERRED) |
| 41 write | SB1 | 20 reset the not-valid-instruction latch; 10 reset the MSP's level-5 request; 08 enable fast task save; 04 enable soft stop; 02 enable fast task load; 01 parity check run; 40 task group 1 (INFERRED, L6). It cannot be read back; the microcode keeps a copy |
| 42 | SB2 | 80 invalid instruction (the SVC path), 20 address-compare stop, 08 first cycle, 04 recomplement, 02 MSP check, 01 carry in. Reset value **08** before Stage 3; on Stage 3 SB2 & A2 = 00 (INFERRED, two sources) |
| 43 | Q | the live Q register |
| 44 | SB4 | 40 task-0 parity, 20 first 2K page accessed, 10 not-valid address, 08 single-bit, 04 multiple-bit, 01 storage exception on a CSP access |
| 45 | SB5 | 80/40 X/Y register parity, 10 MSP bus parity, 01 MSP storage exception (protected or invalid ATR; PMR or PACT load when not privileged) |
| 46 | SB6 | 80 enable address-compare stop, 40 reset the stop, 20 check reset, 10 ECC mode; low bits OPEN. Reset 00 before Stage 3, **14** on Stage 3 |
| 47 | SB7 | 20 2K page trap, 10 refresh, 08 extended cycle, 04 extended register addressing (ATRs 100-17F), 02 ECC source (INFERRED, two sources) |
| 48 | SB8 | check information (INFERRED) |
| 35, 36, 37 | — | read by IBM programs; names and meaning OPEN |
| 60-7F | LSRs | OP1 61:60, OP2 63:62, IAR 65:64, Q copy 66, OP copy 67, XR1 69:68, XR2 6B:6A, ARR 6D:6C, LCRR 6F (the R byte of a trapped SVC), WR4-WR7 71:70-77:76, PSATR 79:78, PSREG 7B:7A, DIR 7D:7C, 7F:7E OPEN |

Reset MSP (`MPLF E,8`, C-01) stops the MSP, sets the PSR to 01, clears SB4
and SB5, sets SB0/SB2/SB6 to the values above and leaves 60-7F, the PMR, the
PACT bytes and the ATRs alone (INFERRED, two sources).

**Research: the stop conditions.**

| Condition | Rule | Grade |
|---|---|---|
| SVC or invalid op code | The MSP stops with SB2 80, OP copy = the op code (F4), LCRR = the R byte, IAR past the instruction, and requests level 5 (I-01). | INFERRED (two sources) |
| Storage exception | SB2 02, SB4 01, SB5 01; level 5 (L6). | INFERRED |
| Soft stop | Enabled by SB1 04. Taken after an instruction that loaded the IAR, unless the next instruction is an SVC; no SB2 bit is set, which is how the nucleus tells it from an event (C-06, I-03, L6). | INFERRED |
| Step | While run control bit 08 (I/O service request, `MPLF E,1` / `E,2`) is on, the MSP stops after every instruction. `E,1` given to a running MSP makes it stop (L6). | INFERRED |
| Address compare | Enabled by SB6 80; compares fetches, operand accesses and CSP accesses against ACR as CCR selects; stops with SB2 20 and the IAR past the instruction (L6). | INFERRED |
| Stop latch, temporary stop | `F,5`/`F,1` set and reset the stop latch (run control 80); `F,3`/`E,F` set and reset a temporary stop request (C-05). How long a stop takes to be honoured is OPEN (B-O6). | VERIFIED (names) / INFERRED (run control 80) |
| Level-5 request | Reaches the CSP only while both the external IL5 request (P3 `IOL 9`/`IOL 8`, Stage 3 `D,5`/`D,4`) and the IL5 interrupt are enabled (I-02, I-01a). It stays until SB1 10 or the CSP's reset IL5 request. An MSP start drops an old unreset request. Its delay is ASSUMED: executed instructions × 4 µs, from an I/O-clock timing in IBM's MSP test (L6). | INFERRED / ASSUMED (delay) |

**Verdict: generalise (new).** Add the status bytes, CCR/ACR/BMR, the
LSR-copy view and the stop latches as MSP state, all unused by As36. Keep the
reset values in a per-generation table (§11); they are not the same on Stage 3.

## 5. The main storage processor

`src/Processors/MainStorageProcessor.*`. Research spec 00 §4 reuses it for the
hardware CSP "with hooks". This section names the hooks.

### 5.1 Calls into the CSP from inside `step()`

**SIM/36.** Four events call the CSP synchronously, in the middle of the
instruction, and act on its answer:

| Event | Where | What happens |
|---|---|---|
| SVC (F4, FC) | `executeSvc`, `MainStorageProcessor.cpp:486-521` | the IAR is set past the SVC, `csp_.svc(req)` runs the call; false stops the machine |
| storage protection | `recoverProtection`, `:225-232` | `raiseStorageProtection` dispatches another task or stops the machine |
| unassigned op code | `:349-375` | `consumeInvalidOpcodeCheck` decides between resuming after it and a program-check stop |
| F5 (XFER) | `transfer`, `:874-893` | `extendedControlStore` runs the language assist; false stops the machine |

Start and stop are host calls too: `start()`, `halt()`, `hardstop()`,
`softstop()` (`MainStorageProcessor.h:84-90`).

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| I-01 | On an invalid op code (the SVC is one), a storage exception or an address-compare stop, the MSP stops itself and requests CSP level 5. The request stays until SB1 10 or the CSP's reset. | INFERRED (two sources) |
| I-03 | The level-5 handler saves CMR and PCSP and switches to real addressing; reads SB2 and run control; on SB2 80 reads the OP copy (67), the R byte (LCRR, 6F) and the IAR (65:64 under PIAR); with SB2 80 and 02 off, treats it as a soft stop and switches tasks. | INFERRED (two sources) |
| C-03 | After the service the CSP resets the MSP (keeping PSR and SB6), writes SB1, starts it, re-enables the external level-5 request and ends level 5. | INFERRED (two sources) |
| C-07 | One SVC class (the "MSP-assisted" calls) backs the IAR up by 3 and restarts the MSP so that it executes the SVC again, then polls SB0. | INFERRED (two sources) for the code |

So on the hardware the MSP does not know whether an event was "serviced": it
stops with a cause in its status bytes, and later something starts it.

**Verdict: generalise.** The MSP should report an event and stop, and let the
CSP decide. As36 then services the event at once and restarts the MSP before
`step()` returns, which keeps today's behaviour; the hardware CSP latches
level 5 and returns to the machine loop with the MSP stopped. Research
spec 00 §3.3 proposes to keep the current interface and have `svc()` return
true with the MSP stopped; a separate event interface (§12) is cleaner,
because then the MSP needs no "if stopped, return" special case after every
call.

### 5.2 Preemption points against the soft stop

**SIM/36.** `atPreemptionPoint_` (`MainStorageProcessor.h:38-41`) is set after
TBN and TBF (`.cpp:423-424`), LA with any Q (`:449`), SVC (`:503`), XFER
(`:880`), LPMR (`:1064`), every BC and JC whether taken or not (`:1072`,
`:1087`), a protection recovery (`:228`) and an unassigned-op-code resume
(`:364`). The header gives the rule as "after branch, jump and other
instructions that modify neither instructions nor data". As36 uses it to
decide where host work may switch tasks (`As36LiveOwner.cpp:229`) and where
the live monitor drains host input (`MonitorCliLive.cpp:369`).

**Research.** C-06: soft stop is enabled by SB1 04 and honoured only after
branch- and jump-class instructions (SY31-9035 10-650 SB1; a patent on the
deferred soft stop). Track L6 pinned it down by running IBM's MSP soft-stop
test: the program has 18 instructions that load the IAR, the last of which
lands on its end-of-test SVC, and the test expects exactly 17 soft stops. The
rule that gives 17 is "stop after an instruction that wrote the IAR (a taken
BC or JC, or L, LA, A or S with an IAR selector), unless the next instruction
is an SVC". No other class of instruction gives that count. INFERRED (one
IBM test, run on every family's copy).

**What differs.** SIM/36 also stops after an untaken branch, after TBN and
TBF, and after LA that does not load the IAR. SSP updates shared data without
locks and relies on not being switched between a test and the store that
follows it. A sequence that tests a flag, falls through an untaken jump and
then sets the flag is indivisible on the hardware, and As36 can switch tasks
in the middle of it when host work is pending.

**Verdict: bug (probable)** for As36's host-work switching; **generalise** for
the hardware: compute one "soft stop allowed here" flag from "this
instruction wrote the IAR" and "the next op code is not F4/FC". Keep the
wider flag only if some caller wants "between instructions" rather than
"where SSP allows a switch"; the live monitor's input drain is such a caller.

### 5.3 Privilege, and the stops the hardware does not make

**SIM/36.**
- L and ST with Q A0-A3 move a PACT byte together with the register
  (`setSelected`/`getSelected`, `.cpp:912-948`); LA with A0-A3 takes the
  operand's PACT (`loadAddress`, `:973-987`). No privilege check.
- LPMR not in privileged mode stops the machine (`:1041-1043`); LPMR with Q
  other than 00 or 80 stops the machine as "treated as an invalid op code"
  (`:1055-1057`).

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| SB5 01 | "MSP storage exception check": an access through a protected or invalid ATR, or an LPMR or PACT load when not privileged (SY31-9035 10-560). | VERIFIED |
| L6 | LA with A0-A3 takes the operand's PACT and is privileged; LPMR keeps 9F and is privileged; Q other than 00/80 is an invalid op code. | INFERRED |
| I-01, I-03 | Both are level-5 events; the nucleus ends the task with an error and the machine runs on. | INFERRED (two sources) |

SA21-9436-5 makes all five instructions privileged with Q A0-A3. The Q-byte
table of each says "These Q-bytes make the instruction privileged so they can
only be used by privileged programs": A (3-10), LA (3-32), L (3-36), ST (3-47)
and S (3-49). That holds even though A and S change only the 2-byte register,
and ST changes no PACT byte. VERIFIED.

**Verdict: bug (probable, low impact).** L and LA with A0-A3 in a
non-privileged task should raise the storage exception; an unprivileged or
malformed LPMR should be the same level-5 event as any other, so As36 ends
the task instead of the machine. No IBM program is known to hit either on
As36 today.

### 5.4 Invalid op codes, F5 and FC

**SIM/36.** An unassigned op code is an Advanced/36 "burst exit": As36
resumes after it unless a request-block bit asks for a program check
(`MainStorageProcessor.cpp:349-375`, `IControlStorageProcessor.h:101-106`).
F5 is the Advanced/36 FORTRAN and BASIC assist (`IControlStorageProcessor.h:108-111`).
FC is always an SVC (`InstructionSet.h:50-59`: SSP 5.1 for the 5363 and 5364
is assembled with FC).

**Research.** I-03 (INFERRED, two sources): the S/36 nucleus's level-5
handler, on an invalid-instruction stop, takes OP F4 as an SVC; FC as an SVC
only when a nucleus configuration flag is on, else as an error; F5 as an
assist; FE by backing the IAR up 2 and restarting; anything else as error 0F.
So F5 and FC exist on the S/36 as well, and in both cases it is the
microcode that decides what they mean.

**Verdict: As36-only** for the burst exit, the assist dispatch and the fixed
FC. For the hardware the MSP must treat every op code other than the
architected ones, F4 and FC included, as an invalid-instruction stop (SB2
80, OP copy = the op code). That is a property of the processor, not of the
CSP, so it should be a mode of `MainStorageProcessor`, not a decision inside
the As36 callbacks.

### 5.5 Prefixed CSP accesses to main storage

This is a CSP instruction-set rule, but it is where the MSP's addressing
convention leaks into the CSP.

**SIM/36.** The MSP addresses multi-byte operands by their rightmost byte: a
2-byte field at *A* is *A*−1 and *A* (`MainStorageProcessor.cpp:895-907`).
`MachineState::readHalf(a)` reads *a* and *a*+1 (`MachineState.cpp:45-50`).

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| I-49 | A main-storage prefix makes the CSP's "word at EA" the halfword whose low byte is at EA: bytes EA−1, EA. The byte forms see the byte at EA. Unprefixed LMH/STMH stay *a*, *a*+1. **Both corrected in section 18.4:** a halfword is always the aligned one holding the address, with or without a prefix. | INFERRED (from the nucleus; the 5362 boot breaks with EA, EA+1); no program was given for the unprefixed form |
| L6 driver rule (a) | IBM's MSP test drivers need EA, EA+1 for a prefixed halfword. | INFERRED |

The two do not fit one rule. Perhaps the prefix forms differ by byte and
word, or by op; **OPEN**.

**Verdict: keep** `MachineState`; it needs no change, because the CSP core
chooses the address. The CSP core should hold the rule in one place behind a
switch, with both readings under test.

### 5.6 Track L6 (the MSP rules), where a CSP sees them

L6 ran IBM's MSP diagnostics on a small MSP model and recorded where SIM/36
differed. SIM/36 has since fixed LA with Q 00 (XR2), sticky decimal overflow,
AZ/SZ status from the stored result, the B zone as minus and ED's status
(PRs #139, #140). ITC addressing operand 1 by its leftmost byte matches
(`MainStorageProcessor.cpp:855-866`). What is left is CSP-visible only:

| L6 rule | SIM/36 | See |
|---|---|---|
| SB1 40 selects task group 1 | group 0 only | §3.2 |
| PACT load and LPMR are privileged; storage exception is SB2 02, SB4 01, SB5 01 | no check; no status bytes | §5.3, §4.4 |
| soft stop after an IAR load (SB1 04); step on run control 08; address compare | none | §4.4, §5.2 |
| an MSP start drops an unreset level-5 request; the request's delay | none | §4.4, §8 |
| 9-bit ATRs, 1FF protects | 13-bit | §3.1 |
| CCR: compare condition high, storage size low | none | §4.4 |

## 6. The CSP interface and its comments

### 6.1 `IControlStorageProcessor.h`

| Line | Comment says | Research | Verdict |
|---|---|---|---|
| 65-68 | The MSP begins hardstopped and is started by the CSP. | MSP stopped at reset (spec 02 §11, INFERRED two sources); only the CSP starts it (C-02). | keep |
| 70-72 | Stage A: "On real hardware the microcode load". | Stage A on the hardware is the service processor's work: reset the CSP, load the IPL ROS into CS (5364: the PC writes 1400 words at 0000; 5362 and 5360 Stage 3: the ROS is at 0000-0FFF), preset the mailboxes (B-02 to B-04, B-06). The microcode load itself (ROS → disk loader → bootstrap at 1F00 → `$IPL` → `$NULC`) is a CSP program, not a host action (spec 04 §1). | generalise: stage A = reset, ROS or stand-in, service processor state |
| 74-77 | Stage B: low storage built, 4 KB of phase 1 at 1000 from sector 8191, a task block at 0F00, the task posted, the MSP running and untranslated. | On a 5362 R4 run the last nucleus read before the first start is 4 KB from sector 8191 to real 1000, an MSP load module; the task block is at 0F00; the first start is a fast task load (SB1 2A) from a request block at 21E0 with IAR 1000, PSR 01, PIAR 00 (INFERRED, executed; the 5364 also starts at IAR 1000). The machine is not wholly untranslated: `$IPL` has loaded task group 0 with identity frames and the CMR is 02 (L-02). | keep the facts; generalise the action: "run the CSP until the MSP is first started" |
| 15-21 | 39 of 60 SVCs are overlapped. | Not re-examined. On the hardware the nucleus classifies (its SVC table at CS 4080). | As36-only |
| 82-90 | `classify`, `isImplemented`, `svc`, `lastRefusal`. | Meaningless for the hardware (spec 00 §3.3). | As36-only |
| 96-99 | Protection is a level 5 interrupt. | I-01. | keep |
| 101-106 | Invalid op code: the A/36 burst exit. | §5.4. | As36-only |
| 108-111 | F5 is the A/36 language assist. | F5 is an assist on the S/36 too, chosen by the nucleus (I-03). | As36-only for the implementation; the comment should not call F5 A/36-only |
| 38-57 | The transient area, IDs 00-40, observable through SVC 50 and 18. | On the hardware the transient area is CS 4C00, managed by the nucleus (spec 02 §8.2, INFERRED two sources); where it keeps "busy" is OPEN (spec 00 A-O4). | As36-only; a hardware CSP offers a read-only "not modelled" view |

The IPL request block: As36 puts it at MS 0E00 (`As36ControlStorageProcessor.h:89`),
and the attachment map is at 0E00 too (`:316`; `docs/microcode.md` notes the
overlap with map bytes 00-27). On the 5362 run the first request block is at
21E0. **As36-only**, and a hazard to keep in mind: the map selectors 0F, 41,
42 and 44 land inside the IPL request block's fields and map table.

### 6.2 `CspControlStorage.h`, the task table

| Claim | Research | Verdict |
|---|---|---|
| SSP R4 and R5 read the task table through transient 03 with +0 bits 08 and 80. | B-33: +0 bit 08 moves words between main and control storage, bit 80 = control to main (INFERRED, two sources). | keep |
| The table is part of the nucleus loaded at 4000; task table 42A0-42C4. | Spec 02 §8.2 lists the nucleus at 4000, its SVC table at 4080 and the task table 42A0-42C4 (VERIFIED in the research's SVC-dispatch work; that row also cites this SIM/36 header, so it is not wholly independent). | keep |
| The same shape on every model from SSP 3.0 to 5.1; `$IPL` clears header byte 2 and byte 7 bits 3F. | Not re-examined by the research spec. | keep, unverified |
| Words past the terminator hold the link-edit fill BFA9. | The research meets the same fill in the 5364's drive table, which nobody fills on its runs. Consistent. | keep |
| 42C8 is past the window. | The nucleus's I/O ring starts at 42C8. Consistent. | keep |

**Verdict: As36-only.** A hardware CSP has real control storage; the
constant table must not be consulted on that path.

## 7. Configuration: models, CSP types, IPL source

### 7.1 `ModelTable`: microcode selectors and the attachment map

**SIM/36.** `ModelTable.h:54-60` and `ModelTable.cpp:48-71`: each model lists
the selectors that the control storage IPL marks FF in the attachment map at
MS 0E00 (5360 and 5360-s3: 0F 41 51; 5362: 0F 42; 5363 and 5364: 0F 44). As36
writes those, the identity byte and the selectors of the disk's UDT record
(`As36ControlStorageProcessor.cpp:448-466`). They are the smallest sets with
which the link tables resolve, not decoded from the code that writes them
(`docs/microcode.md`).

**Research.** B-30 (INFERRED, two sources): `$IPL` copies CS 7C00-7EFF to MS
1000 and marks FF at 0E00 + *b* for every non-zero selector *b* of every UDT
record, so the map is the union of the UDT's selectors (research finding SF4,
open). The R6 rung of the research ladder is "the map `$NULC` and `$IPL`
build equals the one As36 writes for the model".

**Verdict: As36-only.** With a real CSP the microcode builds the map from the
UDT; `microcodeSelectors` is As36's stand-in for that and the R6 check's
expected value. What matters more for the hardware path is that the UDT
records SIM/36 writes are the ones a real machine of the model had, because
the microcode drives devices from them (the research's lesson "the UDT is
the contract"; SIM/36 #135, #136, #138 fixed the 5362 and 5364 records). Two
5362 configurations (codes 83 and 89) need a second fixed disk SIM/36 does
not have.

The identity bytes (`ModelTable.cpp:127-157`: 8E, 8C, 8F, 8B, 8D) match the
UDT walk over IBM's records (spec 06 §2, VERIFIED): **keep**. The storage
sizes (`:174-181`) are SIM/36's own evidence; the research cites them, so they
are not independently checked; the 5363's are unknown in both. `hasMlca`
(5360 and 5362 only) agrees with the research's device map (spec 05 §3).

### 7.2 `CspTypeTable`

**SIM/36.** `ModelTable.cpp:189`: one type, `advanced36`, kind `Virtual`;
`supportsModel` admits every model (`:329-331`). `CspKind::Microcode` exists
(`ModelTable.h:13-16`) and `Machine.cpp:94-96` refuses it. `Machine` holds a
`unique_ptr<As36ControlStorageProcessor>` (`Machine.h:111`) and hands it out
as `nativeControlStorage()` (`Machine.h:54`), which 61 places in `src` use.

**Research** (spec 00 §3.1, spec 06 §3): add a `microcode` type whose variant
comes from the model: the P3 convention for 5360, 5362, 5363 and 5364, Stage 3
for 5360-s3; it supports only those five, not `advanced36`. It stays opt-in.

**Verdict: generalise.** The variant field the table already has is the right
place for the family. `Machine` holds the interface, and each
`nativeControlStorage()` caller either works through the interface or says
"not available on a microcode CSP".

### 7.3 `IplSourceTable` and direct area word 1074

**SIM/36.** `IplSourceTable.h:1-15`: the operator's IPL source selection is
encoded in the low byte of control storage direct area word 1074, which phase
1 reads (fourth instruction) and copies to MS 08A9; phase 1 acts on it only
when 08B2 bit 08 says a removable source was selected. Bits 1C select the
reload source; bit 80 is SIM/36 policy for attended or unattended.

**Research.**
- SVC 0F's word numbers are (4K block, word): word 1074 is block 4, word 32,
  that is CS **4032**, the same location as direct word 41 being CS 0029. The
  software re-IPL transient (`$IPS`) reads it as its request word: low byte 0
  means "nothing to do"; otherwise it passes the word to the disk loader. SSP
  writes it before a re-IPL ("so the next IPL is from disk").
  INFERRED (two sources).
- CS 4031-4032 are mailboxes that the 5364 PC presets at power-on (4031 =
  1234, 4032 = 0000), and an emulator without a service processor must do the
  same (B-02, P-44; INFERRED, two sources).
- The panel's IPL kind and option reach the CSP through processor sense 5 and
  9 (panel display) and 7 (IPL status byte). The ROS chooses its attachment
  path from them (sense 7 bit 20, then which of A0 and B0 answers), and a
  diskette IPL takes the ROS's own diskette path (B-09, P-43, spec 04 §1;
  INFERRED, two sources).

So on the hardware, word 1074 is 0000 after power-on and the panel's choice
does not pass through it. How a diskette or tape IPL on the hardware reaches
phase 1's reload dispatch (who sets 08B2 bit 08 and 08A9) is not known.

**Verdict: As36-only.** Keep the encoding for As36. A hardware CSP takes the
IPL source from the panel model (§12) and leaves 4032 as the service processor
left it. **OPEN**: the hardware path from a panel diskette IPL to phase 1.

## 8. Time

**SIM/36.**
- `GuestClock` (`GuestClock.h:3-10`): machine time is the host's monotonic
  clock since start, plus the machine time a checkpoint carried; the time of
  day is machine time plus an epoch. As36's timers count in it
  (`As36Timer.cpp:200,621-632`). Runs are not reproducible.
- `Scheduler` (`Scheduler.h:1-8`): a discrete-event queue that no device posts
  to; a snapshot refuses a non-empty queue (`MachineSnapshot.cpp:387-388`).
  Its events are closures (`Scheduler.h:19-24`).
- `MachineState::cycles` (`MachineState.h:73-76`): never advanced.

**Research.**

| Rule | Statement | Grade |
|---|---|---|
| spec 00 §5 | One guest thread runs the CSP and the MSP interleaved; host threads only latch input. One clock in instruction units; the 8-ms timer, the I/O clocks and every device delay derive from it. | design |
| TM-10 | IBM's instruction-timing unit pins the CSP instruction time against the I/O-clock tick: the ratio is in [4109, 4110) / 87680, so with a 16 µs tick an instruction is 0.7499 µs (0.75 fails). | INFERRED (two sources: three DIAG texts) / ASSUMED (the absolute 16 µs) |
| P-29, P-30, P-32 | The 8-ms timer fires once per period while on and stays latched until reset; its level code is 0 → L2, 1 → L3, 2 → L1, 3 → L4. The 8 ms comes from its name. | VERIFIED (level code) / INFERRED (period) |
| spec 02 §10 | The 5360 CSP is documented at 4 MHz with a 1 MHz MSP: about 4 CSP instructions per MSP instruction as a scheduling ratio. | INFERRED |
| L6 | The MSP's level-5 request reaches the CSP after executed × 4 µs. | ASSUMED |
| lessons | Device tests check that an interrupt is **not yet** up right after a command; completion must be scheduled on the machine clock, never raised from inside the command write. IBM's diagnostic delays (n × 62 I/O-clock ticks; the diskette's revolution waits) dominate run time, so the clock needs an idle skip to the next event. | INFERRED (TU runs) |

A hardware CSP also keeps the guest's time of day itself, from the 8-ms timer
and what the operator keys at IPL. The host clock must not leak into it, or a
run cannot be replayed.

**Verdict: generalise.** One machine clock in fixed units, advanced by
executed instructions of both processors; `Scheduler` keyed on it with events
that are data (target, kind, argument), not closures, so a checkpoint can hold
them; `cycles` replaced by that clock. `GuestClock`'s epoch stays for As36,
which serves the time-of-day SVCs from the host.

## 9. Devices

### 9.1 What SIM/36's devices are

Every SIM/36 device is **SVC/IOB level**. `VirtualFixedDisk::execute(iob, q)`
(`VirtualFixedDisk.h:41`), `VirtualDiskette`, `VirtualTape`,
`VirtualPrinter`, `WorkStationController`/`WorkStationIob` and
`CommLines`/`CommLinesMlca` read the guest's IOB and complete it in one call,
posting its event control mask; `DeviceSet::PendingCheckpoint`
(`DeviceSet.h:145`) holds the Advanced/36-shaped pending tables. None models
a select byte, an I/O load or sense, cycle steal or an interrupt level.

### 9.2 What the hardware adapters need

Research spec 05 and `devices/*.md`; the common rules:

| Rule | Statement | Grade |
|---|---|---|
| CH-01 | Op B: WR0's low byte selects the attachment; the function is I/O load, I/O sense, control load, control sense, SILSB or JIO; the device's modifier and an operand byte. | VERIFIED |
| CH-02 | WR0 00 is the channel itself (channel error byte, channel register, parity mode; on the P3 families also the timer and I/O clocks). | VERIFIED |
| CH-03, TM-13 | An address with no attachment sets the channel error byte 40 and, with checks on, takes a machine check. The ROS and the IPL probes rely on it. | INFERRED (two sources) |
| CH-05, TM-10, TM-11 | Each attachment drives one interrupt level line (disk, diskette and work station IL4, comms IL2; some routable). The line sets the level's request latch; the device's own reset clears it. SILSB at `level << 4` returns one bit per attachment (B0 01, A0 02, WSA1 20, WSA2 80). | INFERRED (two sources) |
| CH-06 | Cycle steal through an LSR address register (§3.4). | VERIFIED |
| CH-08 | Each device should expose the status bits that lead the microcode into its error paths. | design |

The device map that matters per family (spec 05 §3, VERIFIED or INFERRED in
the device files):

| WR0 low | Device | 5360 | 5362 | 5363 | 5364 |
|---|---|---|---|---|---|
| 00 | channel (and timer on P3) | ● | ● | ● | ● |
| A0 | data storage adapter: disk, diskette, tape; on the 5362 the second DSA (60 MB+) or the data storage controller | ● | ● | ● if it answers | – |
| B0 | second data storage adapter / BDDA; on the 5362 DSA 1 (diskette, 30 MB disk, tape) | ● | ● | ● | ● |
| C0, 90 | work station attachments 1 and 2 | ●, ● (R4+) | ●, ● (R4+) | ●, – | ● (J7), – |
| 80, 40, 50 | SLCA/MLCA, SLCA-E/ELCA, SLCA2 (5362) or 1255 (5360) | ● | ● | IOP | PC |
| 20 | LAN (5360, 5362); the PC doorbell (5364) | ● | ● | IOP | doorbell |
| E0 | 3262 system printer | ● | – | – | PC |
| F0 | I/O controller initialisation (broadcast) | ● | ● | ● | ● |

### 9.3 Shape the research recommends

From the research's lessons, which came out of building these models:

- **Three layers per device: medium, chip, IBM card.** The diskette is
  ID-addressed tracks (a format can rewrite sector IDs, which a flat
  offset-addressed image cannot express), a uPD765-like controller, and IBM's
  DLC 6 register window. The same DLC 6 serves the 5362 (on the data storage
  controller) and the 5364 (on the BDDA). The 5360's diskette is a different
  card (51TD/72MD). Tape the same way: medium = `ITapeBackend`, chip =
  QIC-02, card = the 6157 window on DSA device 2.
- **One data storage attachment, one drive class per variant** (21ED, 10SR,
  WDXX, Solar II/ESDI). The attachment has two buffers with their own
  counters.
- **Drive identity lives on the drive, not in the image**: the 5362 ROS reads
  a drive-type cylinder and writes a CE cylinder at every IPL. A drive
  descriptor (capacity, geometry, type record, CE cylinder) is generated, kept
  outside the user's image, and never copied from IBM media.
- **Bus couplers are routers.** In transparent mode a coupler forwards every
  command but one to a target named by DB1 (the twinax adapter, the data
  storage controller). Model the channel map as address → controller →
  device, changeable at run time, with "wrong target" a modelled machine
  check.
- **Interrupt lines are levels computed from the endpoints each time the CSP
  samples them**, never stored flags that a router has to remember to clear.
- **Model-specific numbers belong in a table**: geometry, private cylinders,
  IPL option, which adapters exist.

**Reuse** (spec 05 §5): `Storage/DiskBackend`, `DisketteBackend` (loaded into
ID-addressed tracks), `ITapeBackend`, `PrinterBackend`, `CommLinkBackend`,
`IWorkStationBackend` and the station hosts. **Bypass**: every `Virtual*`
device, `DeviceSet`'s pending tables and As36's work station code; the real
IOCH microcode reads the IOBs.

**Verdict: As36-only** for today's device classes; the back ends: **keep**.

### 9.4 The work station: twinax at the controller, and TN5250

On the hardware the CSP does not see stations. It loads controller microcode
into a **controller processor** behind a bus coupler (C0, 90): 256-word
blocks by cycle steal (WS-02, INFERRED two sources). That processor is itself
a CSP with 64K words of control storage (CP-55), runs IBM's controller code
and drives a **twinax adapter** (serializer/deserializer, command block
chains). At run time the CSP hands it a work station control field and a data
stream address in level-3 work registers, signals it, and takes an IL4 op-end
interrupt (WS-04, WS-05, VERIFIED). Two ways to emulate it (spec devices
workstation §2):

- **B**: answer at the control-field level. Blocked: the control field's byte
  layout is OPEN (WS-11, SA21-9436's work station controller chapter).
- **C**: run IBM's controller code on a second CSP core, with a twinax adapter
  model and a station model below it. The research prefers C and has the
  adapter model; the **station model** (answering polls, set mode, load
  address, reads and writes as a 5250 display would) is the open part.

**TN5250.** `Telnet5250Session` and `IWorkStationBackend`
(`IWorkStationBackend.h:19-40`: `put`, `putWithInvite`, `tryTakeInput`, save
and read screen) speak 5250 **data streams**, the level SSP writes. Under
option C the controller code turns those streams into twinax station
commands, so the station model holds a display buffer, cursor and keyboard
state and the TN5250 side is fed by **rendering that buffer** (and turning
keystrokes into station input), not by passing SSP's stream through. That is
a new piece: a `TwinaxDisplayStation` that owns a screen model and drives an
`IWorkStationBackend`. On the 5364 the console is the PC's, while other
twinax stations stay on the CSP (PC-01); the station model should sit behind
an interface both a twinax adapter and a PC bridge can feed.

**Verdict: generalise.** Keep `IWorkStationBackend` and the station hosts;
add the station model below the twinax adapter.

### 9.5 Comms, printer, tape, timer

- **Comms** on the 5360 and 5362 are MLCA/SLCA attachments driven by
  microcode (CM rules); on the 5363 an IOP, on the 5364 the PC (spec 00
  A-O5: out of scope until sign-on). The 5362 first target has none.
  `CommLinkBackend` and the link host are reusable below a channel-level
  model.
- **Printer**: the 3262 attachment (E0) is 5360 only; elsewhere printers are
  twinax stations (as built: section 18.3).
- **Tape**: 5362 6157 on DSA device 2; 5360 8809; 5363/5364 through the IOP or
  the PC.
- **Timer**: not an attachment. On the P3 families the 8-ms timer and I/O
  clocks are commands to the channel (WR0 00); on Stage 3 they are processor
  loads and senses (TM-01, INFERRED two sources). They belong in the CSP's
  processor control, driven by the machine clock (§8).

## 10. Checkpoints

**SIM/36.** `MachineSnapshot.h:87-108`: main storage, 128 ATRs, the MSP
registers and PACT bytes, PMR, CMR, `cycles`, the stop state, the scheduler
time, the clock, the current task and request block, the As36 record, the
device pending tables, tape position, stations and printers. The version
history (`MachineSnapshot.h:26-57`) is As36's.

**What a hardware-CSP checkpoint must hold** (research spec 02 §1, spec 03,
spec 05, lessons):

| Part | Contents |
|---|---|
| Control storage | the installed words (up to 64K) and which words hold bad parity |
| CSP registers | the LSRs (64 on P3; the Stage 3 register file blocks), each level's PCR (P-09a), the running level and the interrupted level |
| CSP latches | request latches for levels 1-5, the CSP IL5 latch and enables, interrupt and check enables, the external IL5 enable, the processor error byte, channel error byte, storage error and control bytes, run control byte, BAR, channel register, parity mode |
| Timer | on/off, level code, its latch, the I/O clock counter, time to the next tick |
| MSP | today's registers plus SB0-SB8 (and the SB1 image), CCR, ACR, BMR, the LSR copies (OP1, OP2, OP, Q, LCRR, PSATR, PSREG, DIR, 7F:7E), the stop latch and temporary stop request, running or stopped, a pending level-5 request and its delay |
| ATRs | 80-17F |
| Service processor | the IPL kind and option, the panel lights; on the 5364 the PC interface registers and mailbox state |
| Attachments | per attachment: registers, buffers and counters, interrupt line, drive position, the drive descriptor's private cylinders, the diskette's track IDs, tape position; the bus coupler's target; each controller processor as a whole second CSP state; the twinax adapter and each station's display buffer |
| Time | the machine clock and the scheduled events, as data |

Checkpoints are taken between CSP instructions and never between a prefix
and the instruction it modifies (I-51). Device objects must not hold file
handles or closures; the research's prototype had to reopen images by path
to make its snapshots load. A snapshot taken at a known boot point is how
both the research and the tests got iteration time down (the 5364 `$IPL`
spends 16.9 M of its first 17 M instructions clearing storage).

**Verdict: generalise.** One versioned record with a CSP-kind tag: the shared
part (definition, media, main storage, ATR file, MSP state, clock) is common;
the As36 record and the hardware record are alternatives.

### 10.1 As built: the checkpoint file (version 48)

`save snapshot <file>` writes, and `load snapshot <file>` reads, one gzip
stream. Decompressed it is:

| Part | Encoding |
|---|---|
| magic | the 8 bytes `S36CKPT\0` |
| version | int32, 46 (44 is the first with the index; a 44 file is refused, since its station part predates the line watch; a 45 file is refused, since its diskette tracks carry no recording density) |
| section count | int32 |
| index | per section: its name (string), its length in bytes (int64) |
| sections | each section's bytes, back to back, in index order |

Integers are little-endian. A string is a presence byte (1), then a 7-bit
variable-length byte count, then UTF-8. A section's offset is the end of the
index plus the lengths before it. `MachineSnapshot::readIndex(path)` reads
the magic, version and index; `MachineSnapshot::readSection(path, name)`
reads one section's bytes. Neither constructs a machine or extracts media.
A loader passes over a section it does not know.

| Section | When | Contents |
|---|---|---|
| `definition` | always | the machine definition (`writeConfig`): model, CSP type, IPL source and option, CSP attachments, stations, lines, ... |
| `machine` | always | constructed (bool), trace flags (int32), disk, diskette and tape read-only (bools) |
| `disk0` | always | presence byte, length (int64), the fixed disk image with an overlay attach's sectors laid over it |
| `diskette0` | always | presence byte, length, the diskette file as attached |
| `tape0` | always | presence byte, file count, then per file its relative path, length and bytes (a folder tape; for a one-file image the presence byte is 0) |
| `tape0.file` | a one-file tape image (SIMH `.tap`, AWSTAPE `.aws`) | the file name's extension, then presence byte, length and the file as it is on the host. The loader restores it as `tape0<ext>` beside the other media, so the extension keeps the framing. Since version 51; older builds pass over it |
| `runtime.native` | constructed, native CSP | the native model's record (`writeRuntime`) |
| `runtime.microcode` | constructed, microcode CSP | the microcode CSP's record, below |
| `runtime.printers` | constructed, microcode CSP | each printer's output so far: its counters, the carriage and the job not yet ended. Older checkpoints have none. A build from before it refuses the whole checkpoint: `runtime.microcode` has the printer stations too |

`disk0`, `diskette0`, `tape0` and `tape0.file` are the media sections:
`extract snapshot <file> <section> <out>` (10.2) writes any of them that
holds a medium to a host file, or for `tape0` a folder, and `show snapshot`
marks those as `(extractable)`.

Version 43 and older have no index; this build refuses them by name
("predates the section index"). Checkpoints never
migrate.

**The microcode CSP's record** (`MicrocodeControlProcessor::saveCheckpoint`,
`src/Processors/Microcode/CspCheckpoint.cpp`) is a `CspArchive`
(`CspArchive.h`): fixed-width host-order values (little-endian on every
host SIM/36 builds for), containers with a uint64 count first, and named
part tags (strings) between the parts. The parts, in order:

1. `microcode csp machine`: the model (string).
2. `main storage`: its size, the bytes, the 128 ATRs, the MSP's registers
   (IAR, ARR, XR1, XR2, WR0-7, PSR, PMR, the PACT bytes, CMR), then `msp`:
   the MSP's run state, then `msp hardware`: the status bytes, the event
   latch, CCR, ACR, the LSR copies, the extended ATRs 100-17F, the stop,
   step and level 5 latches.
3. `csp state`: every field of `CspState` (LSRs, level, conditions,
   requests and enables, error bytes, timer, the clock, instruction count,
   stop). `control storage`: the installed size, every word, the
   bad-parity marks. `csp core`: a prefix in progress and a debug resume.
   `msp bridge`: the storage words with recorded checks and the level 5
   timing. `panel`: the IPL option, status and lights. `panel card
   present`: whether the 5362 panel card ran its program, then (if it did)
   `panel card`: its 8051's RAM, special registers, program counter, cycle
   count and interrupt/serial state, and the card's latches (since version
   48; a session without the program refuses such a record, and a record
   without the card drops a card this session has). `run loop`: the
   quantum position and a due MSP instruction (section 17.5).
4. `channel`: the card count, then each card in channel order: `data storage
   attachment` (latches, counters, buffers, timer, serializer, then each
   device slot: present, and the device's part: `diskette card` with
   `diskette medium` and `floppy controller`, or `21ed adapter` with `fixed
   disk drive`); `bus coupler` with `controller processor` (its whole CSP
   state, control storage, scratch main storage, its own channel's two
   cards) and `twinax adapter`.
5. `fixed disk stores`: the sectors each 21ED drive keeps outside the
   volume, by card and device.
6. `twinax stations`: the display stations by port and address, each with
   its buffer, counters, cursor, indicators, read queue and typed keys.
7. `twinax printers`: the printer stations by port and address, each with its
   mode, status and the data it holds. A record that ends before this part is
   older and still loads.

The diskette's part carries every record of an ImageDisk diskette that was
attached writable. SIM/36 keeps an ImageDisk's writes in memory, so the
file in `diskette0` is the one attached, not the one written. A flat
diskette image is written through, so `diskette0` already holds it.

**What a restore needs.** The IPL ROS, from this host: the ROS paths, like
the listeners, are the session's (`set firmware 5362 <file>` before
`load snapshot`). Restore powers the machine on, which builds the cards and
loads the ROS, and then the record overwrites what it holds. A record that
does not fit the machine its definition builds is refused, naming the part
(for example "the number of cards on the channel differs").

**When a save refuses.** A save takes the record before it opens the file,
so a refusal writes nothing:

- the MSP stopped at one of its breakpoints: step past it;
- a twinax chain in flight: the adapter's pending bytes are host closures.
  A chain lasts a few frame times; step a little and save again;
- a card or a storage device with no checkpoint part yet: a new attachment
  must add one (`checkpoint(CspArchive&)`) before it can be saved.

The monitor's own marks (breakpoints, watchpoints, trace, event logs) and
the machine's host-paced clock (`GuestClock`, which only the native model
reads) are not in the record.

**Tested.** `tests/MicrocodeDebugTests.cpp` saves a running machine with the
standard cards, restores it into a machine built for another program, and
checks that both run on to identical records. It also checks the refusals
and a cut-short record. `test/selftest-5362.py` saves DSKT01's setup at
its first menu (520 M instructions, about 50 s to reach), restores it in a
new process (about 10 s, including the keys), types 18 and Enter, and
needs the same CSP status and console screen as the straight run.

### 10.2 Inspecting a checkpoint without restoring it

`show snapshot <file>` and `dump snapshot <file>` read a checkpoint through
`MachineSnapshot::readIndex`, `readSection`, `readDefinition` and
`readNativeRuntime` (`src/Monitor/SnapshotInspection.cpp`). It builds no
machine and extracts no media, and it works with or without a constructed
machine, which it does not touch. `extract snapshot` follows the same rule
for the media: it writes one media section out and restores nothing.

| Form | Prints |
|---|---|
| `show snapshot <file>` | the version; each section with its offset and size; the machine the definition describes (model, CSP type, attachments, IPL source and option); for a constructed machine, the CSP's level, MAR and instruction count, the MSP's IAR and run state, and each controller processor's level and MAR |
| `show snapshot <file> csp[:<address>]` | the register part of `show csp` for the CSP or a controller processor: one formatter, shared with the live `show csp` |
| `show snapshot <file> cpu` | the MSP's registers, as `show cpu` shows them |
| `show snapshot <file> disk` | each 21ED drive's writes since power-on, as cylinder/head/sector runs: how many sectors the volume took, how many only the in-memory store holds (the type and CE cylinders, a read-only volume) with the first 64 bytes of each, and the sectors written with a bad check field |
| `dump snapshot <file> <address> [length]` | main storage, in `dump`'s format |
| `dump snapshot <file> cs[:<address>] <address> [length]` | control storage words, in `dump cs`'s format |
| `extract snapshot <file> disk0\|diskette0\|tape0\|tape0.file <out> [--yes]` | writes that medium to `<out>`: the fixed disk image (an overlay attach's sectors laid over it, as saved), the diskette file, a folder tape as a folder at `<out>`, or a one-file tape image byte for byte (its extension, which says how it is framed, is printed). The bytes stream from the checkpoint in 1 MB pieces, bounded as a load bounds them (4 GB a file), into a `<out>.part-*` file beside `<out>` that is renamed into place, so a failure leaves nothing under the name. An existing `<out>` is replaced only after a yes, or with `--yes`; a command file or piped input without `--yes` is refused, as `create` does. A media section without a medium is refused by name ("the checkpoint holds no diskette"; for `tape0`, "the checkpoint's tape is a single-file image; extract tape0.file", and the reverse) |

On a microcode machine, it reads the `runtime.microcode` record part by
part at its tags. A part tag is a uint64 length and the tag's bytes, and the
record's other strings never hold one. It walks: the machine part (the
model); main storage and the MSP's registers and run state; `csp state`
through the archive's own `checkpointOf`; `control storage`. For a
controller processor it finds the `bus coupler` part whose address matches,
then the next `csp state` and `control storage`; `fixed disk stores` is read
through the archive. A change to those parts'
order or contents has to change the inspection too. The unit test
(`snapshot inspection:` in `tests/MediaInspectionTests.cpp`) compares the
registers read from the file with `show csp` on the machine that saved
them; the `snapshot extract:` tests compare each extracted disk, diskette,
one-file tape and folder tape with the media the checkpoint was saved from.

## 11. Models

The 5362 is the first target. Everything that differs below must come from a
per-model table, not from `if (model == …)` in the core (spec 06 §3).

| | 5360 pre-Stage 3 | 5360 Stage 3 | 5362 | 5363 | 5364 |
|---|---|---|---|---|---|
| CSP convention (M-02) | P3 | **S3** | P3 | P3 | P3 |
| Identity (UDT) | 8E | 8C | 8F | 8B | 8D |
| IPL ROS | none held | 8 KB at CS 0000-0FFF | 8 KB at CS 0000-0FFF | the CSP half of the panel ROM | 1400 words written to CS 0000 by the PC |
| Service processor | panel | panel | panel | panel (same ROM) | the PC: panel functions stop the CSP and the PC emulates them (P-43) |
| MSP card (SB0 reset) | 2B | 60, SB6 14 | 2B | 2B | 2B |
| Disk | A0 DSA, 21ED | A0 | B0 DSA 1 (30 MB, IPL with option 0000) or A0 DSA 2 (60 MB+); 21ED | A0 or B0 by probe; Solar II | B0 BDDA; Solar II (ESDI) or WDXX |
| Diskette | 51TD/72MD card | same | DLC 6, DSA device 6 | DLC 6 | DLC 6 on the BDDA |
| Work stations | C0, 90 (R4+) | C0, 90 | C0, 90 (R4+); C0 must answer or `$IPL` halts | C0 | C0 (J7); console on the PC |
| Comms, tape, printer | on the CSP (MLCA, 8809, 3262) | same | on the CSP (SLCA/SLCA2, 6157), printers twinax | IOP | PC |
| Main storage (K) | 128-7168 | 128-7168 | 128-2048 | unknown | 256, 1024 |

Family-dependent semantics, not encodings (spec 06 M-04 to M-10): MVR's R2 is
absolute on P3 and level-relative on Stage 3; the machine-check level uses
the main level's work registers on P3 and its own on Stage 3; Stage 3 mirrors
its registers in CS FF00-FFDF; parity checks on a sense differ (5360 P3 PEB
80, Stage 3 50, 536x none); an absent device's machine check sets PEB 02 on
the 5360 and 00 on the 536x; the channel bus values at reset differ. Stage 3
is the lowest priority and its register file rule is still a working rule
(spec 02 §4).

For the 5362 specifically, the boot needs: the 30 MB drive on B0 with
IBM-shaped UDT records (SIM/36 #135 and #138 write them now) and the storage
word 00 40; a C0 work station controller present (`$IPL` probes it and takes
a processor-check halt if it is absent); the panel's IPL option (0000 needs
B0). Do not overfit: nothing in the core may assume B0, the PC, or the 30 MB
geometry.

## 12. Proposed seams and names

### 12.1 The seams

| # | Seam | Today | Proposed | Serves |
|---|---|---|---|---|
| S1 | The machine's CSP | `Machine` owns `unique_ptr<As36ControlStorageProcessor>`; `nativeControlStorage()` everywhere (`Machine.h:54,111`) | `Machine` owns the CSP interface, built by `CspTypeTable` kind; the native accessor returns null on a microcode CSP and each caller says "not available" (PR #141 does this: `IControlProcessor::nativeModel()`) | §7.2 |
| S2 | MSP events | four synchronous calls that return "serviced" (§5.1) | the MSP reports an event with its cause and stops; the CSP restarts it. As36 restarts it at once, so its behaviour is unchanged | W11, W12 |
| S3 | MSP hardware mode | one processor behaviour | a mode switch: every non-architected op code (F4, FC and F5 included) is an invalid-instruction stop; soft stop and step honoured; privilege checks on PACT loads; task group from SB1 | §5.2-5.4 |
| S4 | MSP status | none | SB0-SB8, CCR, ACR, BMR, stop latches, reset values per card generation, in `MachineState` | §4.4 |
| S5 | MSP register space | none | a view of system addresses 000-1FF onto `MspRegisters`, the status bytes, the LSR copies and the ATR file, with the SB7 04 fold | §3.2, §4 |
| S6 | ATR file and format | `atr[128]`, 13-bit frame, PACT separate | one file 80-17F with A0-A7 routed to the PACT bytes; an ATR format per family. (`AtrFile` is already As36's per-request-block image, so the shared one needs another name, e.g. `machine::AtrRegisters`) | §3.1, §3.2 |
| S7 | Fast task save area | `RequestBlock` in As36's headers | the hardware part of the layout (to rb+27) in `Machine/`; As36 keeps the rest | §3.5 |
| S8 | Machine clock and events | host-derived `GuestClock`; closure events; `cycles` unused | one clock in instruction units; events as data | §8 |
| S9 | Checkpoint | As36-shaped record | shared part plus an As36 or a microcode CSP record | §10 |
| S10 | Station model | `IWorkStationBackend` at the data stream level | a twinax display station that renders its buffer to the same backend | §9.4 |

### 12.2 The planned names

PR #141 (branch `refactor/control-processor-interface`) has made two of them
real: `processors::IControlProcessor` (the machine's view: model name, kind,
the owned MSP, stage A, stage B, terminate, `nativeModel()`) and
`processors::MspServiceHost` (exactly what the MSP calls from `step()`:
`classify`, `svc`, `lastRefusal`, `recordsSourceMember`,
`raiseStorageProtection`, `consumeInvalidOpcodeCheck`,
`extendedControlStore`). `IControlStorageProcessor` keeps the SVC table and
the transient area.

**`IControlProcessor`.** The split is right. The name drops "storage" from
IBM's term, which every manual and SRC book uses and which `CspKind`,
`CspTypeTable` and `csp_type` keep; that is a small cost, and the name
reads well beside `IControlStorageProcessor` for the virtual-only part.
Keep it. Its stage A and stage B comments are copied from the old header and
carry the hardware errors of §6.1; fix them there.

**`MspServiceHost`.** The name and the contract both describe As36: a
hardware CSP does not service anything inside the call, it receives a stop
with a cause. `classify` and `consumeInvalidOpcodeCheck` are As36-only and
do not belong in what the MSP needs. Proposed: `processors::MspEventSink`,
one method per event (supervisor call, storage exception, invalid
instruction, address compare, soft stop, step stop), each returning one of
**resume**, **stopped: the CSP owns the MSP now** (level 5 pending), or
**machine stop with a reason**. As36 returns resume or machine stop as
today; the microcode CSP returns "stopped". `classify` and the invalid-op
burst exit move behind As36's own implementation.

**`src/Processors/Microcode/`.**

| Planned | Comment | Proposed |
|---|---|---|
| `MicrocodeControlProcessor` | consistent with `IControlProcessor` | keep (or `MicrocodeControlStorageProcessor`, to pair with `As36ControlStorageProcessor`) |
| `CspCore` | fetch, decode, execute, levels, interrupt sampling | keep |
| `CspInstructionSet` | decoder and disassembler; the unit the instruction vectors test; mirrors `processors::InstructionSet` | keep |
| `ControlStore` | keep, but it must own the installed size, bad-parity marks, and the Stage 3 window FF00-FFEF that routes to the register file | keep |
| — | the LSRs: 64 flat on P3, level blocks mirrored in CS on Stage 3 | add `CspRegisterFile` |
| — | processor load and sense, run control, PEB/CEB, BAR, machine checks, the 8-ms timer and I/O clocks | add `CspProcessorControl` |
| — | the family switch of research spec 06 §3 (convention, ROS, service processor, parity check, absent-device PEB, channel bus values, installed CS) | add `CspFamily` |
| `MspLink` | "link" already means comms links in SIM/36 (`SnusnuLink`, `CommLinkBackend`) and link tables in the microcode linker; the research calls it the MSP bridge | `MspBridge` |
| `IoBus` | IBM calls it the **channel** (channel register, channel error byte, WR0 00 "the channel itself"); "system bus" is the MSP card's storage bus | `Channel` (select-byte dispatch, absent-device check, SILSB, JIO, cycle steal) |
| — | power-on: ROS image load, the mailbox presets, the labelled stand-in at 1F00 | add `Bootstrap` |
| — | the panel or the 5364 PC | add `ServiceProcessor` (see below) |

**`Adapters/`.** The planned list is one class per peripheral. The hardware
is one card per attachment with devices behind it, and the research's models
only worked once they were split that way (§9.3). Call the folder
`Attachments/`, IBM's word, so it is not confused with SIM/36's SVC-level
`Devices/`.

| Planned | Comment | Proposed |
|---|---|---|
| `FixedDiskAdapter`, `DisketteAdapter`, `TapeAdapter` | the DSA/BDDA (A0, B0) serves disk, diskette and tape by device number; the drives differ | `DataStorageAttachment`; drives `Disk21ED`, `DiskWdxx`, `DiskSolar`; diskette `Dlc6` card with a `FloppyController` chip (and the 5360's own diskette card later); tape `Tape6157` with a QIC-02 chip, `Tape8809` later |
| `WorkStationAdapter` | four things on the hardware: the bus coupler, the controller processor, the twinax adapter, the stations | `BusCoupler` (a router: DB1 → endpoint), `ControllerProcessor` (a second `CspCore` with its own `ControlStore`), `TwinaxAdapter`, `TwinaxDisplayStation` |
| `OperatorPanel` | it is not on the channel, and on the 5364 it is the PC; the CSP stops and something answers | interface `ServiceProcessor` with `PanelServiceProcessor` (5360, 5362, 5363) and `PcServiceProcessor` (5364 stand-in; later a bridge to a PC emulator); the 5364's channel device 20 is a separate `PcInterface` attachment |
| `IntervalTimer` | the 8-ms timer and I/O clocks are channel commands on P3 and processor operations on Stage 3, not an attachment | part of `CspProcessorControl` |
| — | later: comms line cards for the 5360/5362, the 5360's 3262 printer attachment | `LineAttachment`, `Printer3262Attachment` |

**`src/Firmware/`: `FirmwareTable`, `FirmwareLocator`, `FirmwareExtract`.** The
names fit. What they hold is the per-family IPL ROS (and, optionally, the
5364 PC's service files); the CSP microcode proper comes from the disk, which
SIM/36 already writes. `FirmwareTable` should list images by part number,
family, load address, size and hash, with no bytes; `FirmwareLocator` finds
the user's copy from configuration or the environment, as the microcode gate
does with `SIM36_RELEASE_MEDIA`; `FirmwareExtract` takes the image out of
what the user has (a PC CODE diskette file, the CSP half of a ROM dump). The
stand-in bootstrap is emulator code, not firmware, and belongs in
`Microcode/Bootstrap`.

### 12.3 What still assumes As36 after the split

Checked on `feature/hardware-csp` at `5b602ce` (the split in PR #141 moves
some of these lines, not their behaviour).

| # | Assumption | Where | Why a hardware CSP breaks it | Verdict |
|---|---|---|---|---|
| A1 | An SVC completes inside the call: `executeSvc` calls `svc()` and decides refused or faulted at once. `classify()`'s dispatch class is computed and never acted on: overlapped and delayed calls are served inline too; the field is only printed (`MachineCommands.cpp:114`) | `MainStorageProcessor.cpp:486-521`; `As36Dispatch.cpp:391` | a third outcome is needed: "deferred: the MSP is stopped and level 5 is pending" | generalise (S2) |
| A2 | XFER/F5 completes inside the call (`extendedControlStore` returns bool) | `MainStorageProcessor.cpp:874-893` | same | generalise (S2) |
| A3 | `recoverProtection` expects `raiseStorageProtection` to have dispatched a survivor before it returns; `consumeInvalidOpcodeCheck` is the A/36 burst exit | `MainStorageProcessor.cpp:225-232,349-375` | the hardware returns with the MSP stopped and nothing dispatched yet | generalise / As36-only |
| A4 | `stopOnServiceFault` reads `m_.faulted()` right after the call: same thread, same step | `MainStorageProcessor.cpp:193-210` | a microcode CSP's main storage accesses happen later, on its own instructions; a CSP access fault is a CSP machine check (§3.3), not an MSP stop | generalise |
| A5 | Monitor commands issue SVCs directly | `WorkStationCommands.cpp:1359-1363`, `CspCommands.cpp:780-785`, `MachineCommands.cpp:109-112` | there is no "call an SVC" on the hardware; refuse them by kind | As36-only |
| A6 | The 16 MB backing store applies only to the virtual kind; the SRC state describers and the MSP member resolvers are wired to As36 | `Machine.cpp:58-61,102-112` | the microcode CSP gets installed storage only (right); it needs its own describers (CSP level, LSR 0B history) and member resolution from SSP's control blocks, or none | generalise |
| A7 | `Machine::reset()` resets the MSP and clears the scheduler before stage A | `Machine.cpp:339-347` | on the hardware the CSP's microcode resets the MSP (`MPLF E,8`); power-on is a system reset of both, then stage A. Clearing the scheduler is right; the MSP reset should be the CSP's, or a system reset that sets the reset values of §4.4 | generalise |
| A8 | Start and IPL use As36-only `systemPowerOffRequested()` and `idleEventWait()` | `MonitorCli.cpp:471`; `MonitorCliLive.cpp:108,117,169,342,431-432,596,843` | the hardware has a power-off request (`MPLF F,F`) and a CSP wait (`F,E`) instead; the run loop needs those as kind-neutral queries | generalise |
| A9 | The panic dump and its runtime record need the native model | `PanicDump.cpp:245,257,293,538`; `MachineSnapshot.cpp:512` | §10 | generalise |
| A10 | A function-local static `lastNegotiationYield` in the run loop is shared by every machine in the process | `MonitorCliLive.cpp:418-422` | two machines (an As36 and a microcode CSP side by side, as the differential tests want) would share one yield timer | **bug** (latent, test-visible) |

## 13. Probable bugs in today's As36 path

These affect, or could affect, what As36 does now. Each goes to `main` on its
own.

| # | Bug | Where | Evidence | Fix | Impact |
|---|---|---|---|---|---|
| B1 | PMR bit 0 polarity inverted: SIM/36 takes 80 = dispatching enabled | `MspRegisters.h:55,69`; `As36Dispatch.cpp:170-188,625-629,649-651` | SA21-9436-5 1-29 PMR table and SY31-9035 10-568: bit 0 on = dispatching disabled (VERIFIED). SSP's own LPMR 80 / LPMR 00 bracket around a time-of-day call reads as disable/enable only under the manual's polarity | `dispatchingDisabled()` = bit on; SVC 1E and the others clear it; run the volume gates | After such a bracket As36 believes dispatching is off and runs only the queue-header-37 task; while SSP has it off, As36 switches |
| B2 | Preemption points too wide: untaken BC/JC, TBN, TBF and non-IAR LA count | `MainStorageProcessor.cpp:423-424,449,1072,1087`; used at `As36LiveOwner.cpp:229` | soft stop only after an instruction that wrote the IAR and not before an SVC (C-06; IBM's soft-stop test expects exactly that count; INFERRED) | a separate "soft stop allowed" flag for host-work switching | a host-posted task switch can fall between a flag test and the store after it Withdrawn for the native model: it follows the Advanced/36 host interpreter, whose yield point is a budget of 32 branch-type instructions, and which opcodes count is not known. The hardware mode uses C-06. |
| B3 | L and LA with Q A0-A3 load PACT without a privilege check | `MainStorageProcessor.cpp:923-926,979-983` | SB5 01 includes "PACT load when not privileged" (SY31-9035 10-560, VERIFIED); L6 | raise the storage exception as for a protected page | an unprivileged program can switch its own addressing to real |
| B4 | An unprivileged LPMR, or LPMR with Q not 00/80, stops the whole machine | `MainStorageProcessor.cpp:1041-1057` | storage exception / invalid instruction, a level-5 event the nucleus turns into a task error (I-01, I-03) | route both through the protection/invalid-op path so As36 ends the task | one bad program halts SIM/36 |
| B5 | `loadPsrFromWmpr` keeps 20/10/08 and keys on 04 instead of 02 | `MspRegisters.cpp:27-34` | R-09 (SY31-9035 10-650, VERIFIED) | remove it and its test | latent: no caller |
| B6 | Reset sets the PSR to 00 | `MspRegisters.cpp:64` | R-09a: 01 (VERIFIED) | reset to 01 | latent: the IPL request block loads 01 |
| B7 | `lastNegotiationYield` is a function-local static shared across machines | `MonitorCliLive.cpp:418-422` | A10 | make it a member of the run loop's owner | latent; shows when two machines run in one process |

Comments that state wrong hardware facts (no behaviour change):

- `MachineState.h:44-45`: "Each holds 9 bits; 0x1FF marks the page
  protected", while the code uses a 13-bit frame and the E000 bits (§3.1).
- `IControlStorageProcessor.h:108-111` (and `MspServiceHost` in PR #141): F5
  is not A/36-only (§5.4).
- `IControlStorageProcessor.h:70-72` (and `IControlProcessor` in PR #141):
  stage A is not the microcode load on the hardware (§6.1).
- `As36Dispatch.cpp:172-176`: the polarity note (B1).

## 14. Open questions

| Question | What would settle it | § |
|---|---|---|
| ATR width per family (9 bits or 13), and how a 2048K 5362 reaches storage above 1 MB | a 536x maintenance page, or a 5362 trace with more than 1 MB | 3.1 |
| CMR group codes 2 and 3 (ASSUMED A0 and 80) | a page with the CMR bits 5-6 table, or a trace of a CMR 03 CSP access to task ATRs | 3.3 |
| Prefixed main-storage halfword: EA−1/EA (nucleus) or EA/EA+1 (MSP test drivers); per op or per byte/word form | an IBM test with a main-storage prefix and a halfword | 5.5 |
| Where the IAR stands after a storage exception (privilege of A/S with A0-A3 settled: SA21-9436-5 3-10, 3-49) | an MSP diagnostic that tests it | 5.3 |
| What the command router (task 0009) sees in XR1, XR2 and WR6 when a System Request wakes it; the native model wakes it with its wait registers as a workaround, and the next key then opens console mode | a microcode-CSP run of SSP 7.5 with a System Request at an idle menu | 9.4 |
| Soft-stop and temporary-stop latency; the level-5 delay (ASSUMED) | timing charts | 4.4, 8 |
| SB6 bits 04-01; registers 35-37 and 7F:7E; SB0 after an SVC stop with fast save on the P3 card (3E is INFERRED) | SY31-9035 page images; an MSP diagnostic | 4.4 |
| Whether the fast save stores ATRs | SY31-9035 10-865 detail, or an IBM program that reads them back | 3.5 |
| On the hardware, how a panel diskette or tape IPL reaches SSP phase 1's reload dispatch (08B2, 08A9) | a trace of a diskette IPL through the microcode | 7.3 |
| The attachment map the microcode builds against As36's (rung R6; finding SF4) | running `$IPL` on the hardware CSP | 7.1 |
| The work station control field layout; the twinax station's command set | SA21-9436's work station controller chapter; the controller TUs | 9.4 |
| Factory disk sectors 0-31 and the code at 1F00 (a SIM/36 disk needs the labelled stand-in to IPL through the ROS) | a real disk's first sectors | 6.1 |
| The 5360 pre-Stage 3 ROS; the 5363's storage sizes | a panel ROS dump; 5363 manuals | 11 |
| B1 and B2: how often SSP depends on them on As36 | a volume gate run with each fixed, and a trace of host-posted switches | 13 |
| Station rules not yet modelled: exception 0C for a counter loaded at or past the presentation space (seen in em34xx; a Move Data already refuses one), Write Immediate Data keeping the address counter (seen in em34xx; needs a checkpoint field), 1A with the reference counter behind the address counter, and the 16-byte queue limit (exception 08) | an SSP or setup run that depends on them, checked in em34xx | 18.3 |
| The DSA repeated write's limit to moves under IOL 9 0E, ASSUMED | a microcode trace of a fill under another mode, or the CSP's own routine for it read in full | 18.5 |

## 15. Running the cross-check

The microcode CSP is accepted against the research emulator: both run the
5362 IPL ROS from power-on, with the MSP attached and no channel attachment,
and their instruction traces must be the same line for line up to the CSP's
first stop. The reference trace is derived from IBM's ROS, so it is made on
the user's machine and kept outside the repository, like the ROS itself.

**The reference codes.** `trace src` prints a line, tagged `src`, for each
system reference code that stays up for 100,000 CSP instructions, or that
the CSP stops with: `SRC E080 after 3 CSP instructions`. Programs flip
through codes too fast to read; `break csp src change report` shows them all.
The microcode CSP starts with it on, so an IPL shows its progress on the
console; `trace off` turns it off, and choosing other classes replaces it.

**The trace.** `trace csp` writes one line per CSP instruction through the
monitor's tracer, tagged `csp` (the format is in
`src/Processors/Microcode/CspTrace.h`):

```
<count> <level> <address> <word> <word2> <src>
```

the instructions executed before this one (10 decimal digits), the level that
ran it (`0`-`5`, `M` for the machine-check level), its control storage
address, its word, the second word of a two-word instruction (else `0000`),
and LSR 0B after it. An op-3 prefix and the instruction it modifies are two
lines; the instruction that stops the CSP is the last line.

**By hand**, from a command file:

```
set machine csp-type microcode
set firmware 5362 /path/to/8264791.bin
trace csp
ipl pause
step 50000000
trace off
show csp
```

The monitor's ordinary commands drive it; there is no command of its own.
On the microcode CSP, power-on loads the ROS and resets the CSP and runs
nothing, so `ipl pause` stops before the CSP's first instruction and the
trace starts there. `step` counts CSP instructions (section 17.5) and,
like `start`, runs the MSP only once the microcode has started it. `step` and `show csp` report
the instruction count, the level, the SRC and the stop.

**The gate.** `test/csp-ros-5362.py` (ctest `csp_ros_5362`, label
`show firmware`) does the same, takes the `csp` lines out of the output and
compares them with the reference. It
needs:

| Variable | What |
|---|---|
| `SIM36_FIRMWARE_5362` | the 5362 ROS file (or `SIM36_FIRMWARE_MEDIA`, a folder holding it) |
| `SIM36_CSP_XCHECK_REF` | the reference trace |
| `SIM36_CSP_TRACE_KEEP` | optional: a folder to keep SIM/36's own trace in |

Without the ROS or the reference it is skipped (77). On a difference it
prints the first differing line, which fields differ, and the twenty lines
before it. The unit test `csp ros: the 5362 ROS runs from reset to its stop`
does the same run in process when the same variables are set.

**The reference** comes from the research repository's `tools/csp_xcheck.py`
(private): `csp_xcheck.py ref -o <trace>` runs its emulator in the same
configuration and also prints the stop, the SRC trail and the instruction
count; `csp_xcheck.py compare A B` compares any two traces.

The reference emulator's time model is 0.7499 µs per CSP instruction, and the
ROS reads the I/O clocks and takes timer interrupts during its tests: a CSP
whose instruction time differs (750 ns exactly, for example) leaves a wait
loop one pass earlier and drifts from the reference by a few instructions,
even though it reaches the same stop with the same SRC trail.

## 16. Milestone 2: where it stands

`csp_type microcode` with model 5362 builds `MicrocodeControlProcessor`
(`src/Processors/Microcode/`): the core, the register file, processor
control, the channel, the panel and the MSP bridge on SIM/36's own MSP.

Done when, and met:

- the research ISA vectors pass as unit tests on the real parts (110 of
  113; the 3 left are Stage 3 family vectors, skipped until that family);
- the bridge vectors MB-01..26 pass against the real MSP with its hardware
  surfaces on;
- with the user's 5362 ROS and no channel attachments, the run matches the
  research emulator instruction for instruction to its stop point
  (`csp_ros_5362`, section 15);
- nothing changes for the native model: the no-volume set, the SSP 7.5
  volume gates, autoinstall with the end-to-end gates, and the licensed
  program gate give the same results as main, test by test.

Choices to recheck as later milestones reach them:

| Choice | Grade | Why it stands now |
|---|---|---|
| The external level 5 request is enabled at reset | ASSUMED | the spec's reset table is silent; the research model starts it on |
| One CSP instruction is 0.7499 us | INFERRED | the I/O clock self-test bounds the ratio (P-32); 0.75 us diverges from the reference |
| With checks disabled an error sets the PEB and the CSP runs on | HIGH (P-35) | the research model stops instead; no ROS path reaches it |
| A refused CSP main storage access sets SB4 01 and enters the machine-check level with no PEB bit | PARKED (B-O4) | the PEB bits for it are not known |
| CSP main storage beyond installed storage fails with SB4 10 | ASSUMED | the research model wraps the address |
| CMR groups 2 and 3 are A0 and 80 | ASSUMED | W9 |
| The MSP temporary stop request holds the MSP at its next preemption point | ASSUMED | no source gives its effect |
| A fetch beyond installed control storage reads the fill; only data accesses raise PEB 08 | ASSUMED | I-30 names data accesses |
| Processor load 7 passes the register byte | PARKED (EA56) | the ROS does not use it |
| The gate's machine has a blank volume no attachment uses | stopgap | `[machine] volume` is required; milestone 3 attaches disks |

Next, milestone 3: the 5362 attachments on the channel (the disk first),
so the ROS's disk loader reads the IPL sectors and `$IPL` runs to the MSP
start.

## 17. Debugging the microcode CSP: the command surface

The microcode CSP gets the monitor's debugging tools that the MSP has, unless
a tool does not apply to it. It gets them through the existing verbs, with no
new verb and no new command family. Each storage verb takes an optional
leading address-space word `cs`, control storage. Without it, a verb means
main storage, as it always has. This holds on both kinds of CSP.

### 17.1 Survey: each MSP tool and its CSP form

| MSP tool | CSP form | Notes |
|---|---|---|
| `step [n]` | `step [n]` | CSP instructions on the microcode CSP (done; what it counts: 17.5) |
| `start`, `stop` | the same | `start`, like `step`, must not start the MSP itself: the microcode does |
| `trace msp`, `isn` | `trace csp` | one line per CSP instruction (done) |
| `show cpu` | `show csp` | level, the local storage registers of the level that is running and of each level, the PCR conditions, the interrupt requests and enables, the PEB/CEB, the BAR, the stop |
| `set iar\|xr1\|...` | `set csp <register> <hex>` | `lsr<nn>` (00-3F), `mar` (the running level's address), `bar`; `set` already has families (`set machine`, `set station`); `set csp` sits beside them as `show csp` sits beside `show cpu` |
| `dis [a] [n]` | `dis cs [a] [n]` | word addresses; the default is the running level's next instruction; two-word BX/BALX/IOBOC show both words |
| `dump <a> [len]` | `dump cs <a> [len]` | words, eight a line, address in words |
| `poke <a> <bytes>` | `poke cs <a> <words>` | 16-bit words |
| `findmem <bytes>` | `findmem cs <words>` | over the installed words |
| `watch <a> [len]\|off\|list` | `watch cs <a> [len]` | reports each store to control storage and runs on, as `watch` reports writes to main storage; `watch off` clears both kinds |
| `break <a>\|list\|clear` | `break cs <a> [name]` | stops before the instruction at that control storage address, at any level; `break list` lists both kinds; `break clear` clears both, `break clear cs <a>` one |
| MSP `break` on the microcode CSP | the same | today it stops the MSP and the microcode runs on; it must stop the run loop instead (a bug, fixed here) |
| `save main <file>` | `save cs <file>` | the installed words, big-endian, as a ROS file is laid out |
| `load main <path> <a>` | `load cs <path> <a>` | big-endian words; sets nothing else (no IAR on the CSP) |
| `breakm`, `whereis`, `show addrmap`, `show tasklist` and the other SSP-structure commands | none | they name SSP members, tasks and address translation. They read main storage and already work, or already refuse with "needs the native control storage model". No CSP counterpart: SIM/36 has no names for IBM's microcode |
| `save snapshot`, `load snapshot` | the same | the microcode CSP's record (section 10.1); `show snapshot <file>` and `dump snapshot <file>` read a checkpoint without restoring it, and `extract snapshot <file> <section> <out>` writes one of its media to a host file (10.2) |
| `patch` | none | research patches of the native model's host code |

On the native CSP the `cs` forms refuse with one message: "control storage
belongs to the microcode CSP; this machine's CSP is <type>".

### 17.2 Rules every form keeps

- The same argument rules as the MSP form: hex addresses and data, the same
  defaults, the same messages for a bad or out-of-range address, with
  "installed control storage" in place of "main storage".
- A breakpoint stops the run the way an MSP breakpoint stops it, by the stop path, and reports one line. Then `step` or `start` goes on
  past it: the first instruction after the stop does not stop again.
- Nothing changes for the native CSP or for a machine with no debug state
  set: no new cost in the CSP's instruction loop when no breakpoint or watch
  is set.
- Command completion and `help` show the `cs` forms.

### 17.3 Done when

Each row above has a unit test on a microcode machine with a tiny CSP
program in control storage, and a test that the native CSP refuses `cs`.
The `csp_ros_5362` gate still agrees with the reference. The no-volume
suite gives the same results as main.

Met: `tests/MicrocodeDebugTests.cpp` (`csp debug:` cases) runs each form on
a 5362 whose ROS file is a few words of the test's own, checks the native
refusals, and checks completion.

### 17.4 As built

| Form | Prints, or does |
|---|---|
| `dis cs [a] [n]` | `aaaa  wwww [wwww]  <instruction>`; default the running level's MAR, 16 instructions; the word after a prefix is shown as the prefix modifies it |
| `dump cs <a> [len]` | `aaaa  wwww ...`, eight words a line; `len` hex words, default 40 |
| `poke cs <a> <words>` | hex digits joined, four a word (as `poke` joins bytes); `poked n words at cs aaaa` |
| `findmem cs <words>` | `findmem cs aaaa` per match, then `findmem: n matches for m words` |
| `watch cs <a> [len]` | `len` hex words, default 1; each store prints `watch cs aaaa <- wwww (was wwww)  at cs iiii, level l` and the CSP runs on; `poke cs` is reported too |
| `watch <a> [len]` | on the microcode CSP a write by a CSP instruction (a cycle steal or a store into main storage) ends its line with `by cs iiii, level l, instruction n`: the instruction that stored, its level and the CSP's count |
| `watch list` | both kinds: MSP ranges, then `cs` ranges |
| `watch off` | clears both kinds |
| `break cs <a> [name]` | `breakpoint set at cs aaaa (name)` |
| `break list` | MSP breakpoints, then `cs aaaa  name` lines, one count for both |
| `break clear` | clears both kinds |
| `break clear cs [a]` | one control storage breakpoint, or all of them without `a` |
| `save cs <file>` | every installed word, big-endian |
| `load cs <path> <a>` | big-endian words; the path is resolved like `load main`'s |
| `show csp` | the status line; the running level, MAR, MAB, WR0-7 and PCR; each level's MAR/MAB; LSR 00-3F; the requests, timer latch and enables; the IL5 latch and enables; PEB, CEB, SEB, SCB, BAR |
| `show atr all` | every ATR by system address, eight a line with the group named: task group 1 (80), the PACT registers on the A0 line (dir, xr1, xr2, iar, reg, atr, csp; PCSP bit 80 is the CSP's own translation), I/O ATRs 40-63 (A8), task group 0 (C0), I/O ATRs 0-31 (E0). `show atr` alone stays the task's 32. It is how a cycle steal's target is checked against the CSP's own view of storage |
| `set csp lsr<nn>\|mar\|bar <hex>` | `mar` is the running level's; `bar` takes 0 or 1 |
| `set tape0 wrap on\|off` | the 6157's wrap connector: `on` unplugs the drive's signal cable at the adapter and puts the test plug in its place, as the 5362 checkout asks (18.7); `off` plugs the drive back. `show tape0` says where the plug is. The cartridge stays in the drive. |

Every form takes a processor selector: `cs:c0`, `csp:c0` and `trace
csp:c0` address the work station controller's processor (section 18.2).

A stop at a breakpoint is one status line, for example
`CSP: 2 instructions, level 0, SRC 0000, stopped: breakpoint at cs 0002` or
`... stopped: MSP breakpoint at 0000`. `stop` prints the same status line
after the CSP instruction count. `step` and `start` go on past it.

Where the build differs from 17.1 and 17.2, and why:

- **`watch cs` reports and runs on, like `watch`.** The first build
  stopped on a watched store, as 17.2 had it. That made one verb behave two
  ways, so it reports instead; `break cs` on the instruction after the store
  is the way to stop there. `poke cs` goes through the store path and is
  reported, as `poke` is to `watch`. `load cs`, like the ROS load at
  power-on, is a bulk load and is not.
- **Paths.** `save main` and `save cs` resolve a relative path against
  the command file's folder, as `load main` and the snapshot commands already did.
- **`set machine csp-type` completion** offers every CSP type, not only
  `advanced36`. The CSP's own stop details print hex in capitals, as every
  other monitor message does.
- **`watch list` is new for both kinds.** `help` listed it, but the MSP
  handler took `list` for an address.
- **`break clear cs` with no address** clears the control storage
  breakpoints only, as `break clear` clears all.
- **`load cs` refuses** a file of an odd size or one that does not fit
  in installed control storage; a CSP program cut short is worse than
  none. `load main` still loads what fits below the end of main storage, as
  it always has, but now says so: `loaded n of m bytes at aaaa; the last k
  did not fit ...` (it used to report all m bytes loaded).
- **`cs` is a keyword in the first position.** A file literally named `cs`
  for `save main` or `load main` is written `./cs`.
- **`set csp` on the native CSP** refuses with "the CSP registers belong to
  the microcode CSP; this machine's CSP is <type>", the same pattern as the
  `cs` forms' message.
- **Resuming.** From a control storage breakpoint the instruction there
  runs without a second clock tick or interrupt sampling. From an MSP
  breakpoint the MSP's instruction runs first, where the breakpoint held
  it. The run loop's CSP/MSP quantum carries on across a stop, so a run
  with breakpoints, the MSP's or the CSP's, runs the same instructions in
  the same order as one without (17.5).
- **Media, not storage: `dis cs module`, `show lib cs` and the diskette
  inspection forms** (docs/microcode.md, "Inspecting the media"). `dis cs
  module <name|id>` disassembles a microcode module from the diskette or
  from the disk's load-module directory, at its linked addresses, with the
  `dis cs` listing. It is a source word after `cs`, not a new verb. `show lib cs`
  lists the control storage library as `show lib <name>` lists an SSP library.
  These forms, and `vtoc`, `show lib`, `show disk0 sector`, `show tape0 files`, also work
  before IPL on the attached images, read-only and without constructing a
  machine. `read diskette0` and `read disk0` issue native SVCs and still refuse on
  the microcode CSP; the media forms cover inspection there.
- **The 21ED drives' own sectors: `show disk0 map` and `show disk0 sector <n>`.** A drive
  keeps its type and CE cylinders, and any write a read-only volume
  refuses, in its in-memory store (18.6), outside the disk image.
  `show disk0 map` lists each drive's writes and where they went, and
  `show disk0 sector <n>` shows a held sector from the drive. Both go through
  `MicrocodeControlProcessor::fixedDiskStores()`, which is read-only.
  `show snapshot <file> disk` reads the same store from a checkpoint.
- **`trace disk` counts the microcode CSP's diskette reads and writes.**
  After each READ or WRITE DATA command a line gives the records it moved
  and the totals of commands and records so far (the wrap's own tracks are
  not counted).
- **`start` on the microcode CSP** no longer calls the MSP's start; like
  `step` it leaves the MSP to the microcode (bug 2 of 17.1). An MSP
  breakpoint stops the run loop (bug 1).

### 17.5 What `step N` counts

On the native CSP `step N` runs N MSP instructions: the MSP is the only
processor that runs instructions. On the microcode CSP the CSP is the
processor the run loop drives, and the MSP runs only while the microcode
has it started, so `step N` counts **CSP instructions, and only those**:

- **N CSP instructions as the core counts them**, the number `show csp`
  and the status line give. A prefix and the instruction it modifies are
  two. They run as one step (I-51: no interrupt, no clock tick between), and
  a step never splits them, so a step that would end between them runs
  both and reports N+1. `stepped n CSP instructions` is always the true
  count.
- **The MSP runs as it would in an uninterrupted run.** While it runs, the
  loop gives it one instruction after each quantum of up to four CSP
  instructions (section 8). The quantum is counted in steps, as the CSP's
  clock is. It and an MSP instruction that is due after it outlive the
  command. A step ends right after its last CSP instruction; if that
  instruction finished a quantum, the MSP instruction that follows is the
  first thing the next `step` or `start` runs. So `step a` then `step b`
  runs exactly the instructions, CSP and MSP, of `step a+b`. The monitor's
  slices (`start` runs in slices of 16384) no longer show in the guest's
  timing either.
- **Stops end a step early** as before: a breakpoint, the MSP's or the
  CSP's, a BEA3, a wait, a power-off request.

Before this (2026-12-27), the limit counted steps, so each prefixed pair
in a step added one instruction to it. Each call also started a fresh
quantum and ran the MSP after the last, partial one. `step 1` eight times
after the MSP started had run seven MSP instructions; one `step 8` ran two.
The DSKT01 and ROS gate counts did not move: option 0000 still ends at
SRC 194F after 469,252,877 instructions, and the ROS gate still agrees on
2,450,031.

`ipl pause`, as before, stops before the CSP's first instruction.
`tests/MicrocodeDebugTests.cpp` checks the sums, the prefix pair, and a run
resumed from an MSP breakpoint against one never stopped.

### 17.6 Audit after the attachments' bring-up (milestone 3)

Bring-up of the DSA, the diskette, the fixed disk, the work station
controller and the console ran the microcode for hundreds of millions of
instructions. The questions agents asked of the monitor, and the shell and
Python scripts they wrote when it could not answer, show what is missing.

| Question bring-up asked | How it was answered | Gap |
|---|---|---|
| What led to this stop (a BEA3, a wait, an unexpected level)? | rerun to N minus a few thousand, `trace csp`, step the rest, read the tail | no record of the recent past without a rerun and a full trace |
| Where is it spinning? | sort and count a trace's addresses | no profile |
| Which segment or test step is running, each time it changes? | a script that steps in chunks and dumps a control storage word; or a breakpoint at the dispatcher, then 80 times `step`, `show csp`, and a parse of the output | a breakpoint can only stop; it cannot report and run on as `watch` does |
| When does the SRC change, and to what? | step in chunks and read `show csp` | no SRC condition |
| When does it enter level n? | trace and grep | no level condition |
| When does the microcode talk to device xx? | `trace disk` (only the disk cards), trace and grep for IO instructions | no channel-wide I/O log, no stop on a device |
| What does this code do? | `dis cs` plus a private notes file read beside it | no private names at run time |
| The state of each card | `show devices` (each card's describe()), `show csp`, `show csp:c0` | none: already there |
| Every console write | `trace ws` | none: already there |
| Stores into a control storage word (segment id, step table) | `watch cs` (cycle-steal stores go through it too) | none: already there |
| Run until an address or a count | `break cs` then `step <large>`; `step n` | none for the address; `step` itself belongs to the follow-up track (exactness), so no `step until` here |

The MSP side has the same gaps for history, profile and reporting
breakpoints. It has no SRC, levels or channel, so those conditions are the
microcode CSP's only.

**Decided additions.** All extend existing verbs: `trace` gets two
classes, `show cpu` and `show csp` get sub-words, `break` gets condition
forms and one modifier, and `set csp` one keyword. No new verb.

| Form | Does |
|---|---|
| `trace history` (a class, combined with others as usual, e.g. `trace csp,history`) | keeps the last 65536 instructions of each processor in a ring: for the microcode CSP and each CSP/I the trace record (count, level, address, words, SRC); for the MSP its IAR, instruction bytes and count. Off by default; nothing is recorded and nothing costs while it is off |
| `show csp[:c0] history [n]` | the last n (default 32) recorded instructions, oldest first, in the trace line format with the disassembly, and a marker where the level changes |
| `show cpu history [n]` | the same for the MSP: count, IAR, bytes, disassembly |
| `show csp[:c0] hot [n]` / `show cpu hot [n]` | the n (default 16) addresses that occur most in the ring, with counts and shares: where it spins |
| `break csp[:c0] src <hex>\|change` | stops after the instruction that sets the SRC to the value, or changes it |
| `break csp[:c0] level <0-5\|m>` | stops after the instruction that entered the level (an interrupt is taken before its first instruction, so the stop is after that first instruction) |
| `break csp[:c0] io <device>[-<device>]` | stops after an I/O instruction or SILSB on the processor's channel that addresses the device (or range) |
| `break cpu svc [<R>]`, `break cpu stop` | the MSP's events on the microcode CSP: stops the run before the CSP's next instruction after the MSP stops itself for an SVC (with that R byte, or any) or for any reason (SVC, F5, invalid instruction, storage exception, address compare, soft or step stop), and requests level 5. On the native CSP it refuses: the native CSP serves SVCs itself, and `trace svc` shows them |
| `... report` on any `break` form (`break cs 6495 report`, `break csp src change report`, `break 1234 report`) | the breakpoint prints one line and the processor runs on, as `watch` does: the count, the level, the SRC, the address and the running level's WR0-7 (MSP: IAR, XR1, XR2, ARR, PSR) |
| `break list`, `break clear`, `break clear csp[:c0]` | list and clear the condition forms too; `break clear csp` only the conditions |
| `trace io` | one line per operation on the microcode CSP's channel and on each CSP/I's: count, processor, level, instruction address, operation, device, modifier, value. Cheap enough to leave on for a slice |
| `set csp[:c0] symbols <file>\|off` | loads a private symbol file (`<hex address> <name>` lines, `#` comments) for that processor's control storage at run time. `dis cs` prints a label line, `show ... history`, `hot`, breakpoint stops and reports name `name+off`. The file stays outside the repository; SIM/36 ships none |

**The naming rule.** One letter apart, on purpose, and the same everywhere:
`cs` is control storage, an address space (`break cs 6495`, `dis cs`,
`watch cs`); `csp` is the CSP as a processor and its events (`show csp`,
`break csp src change`, `trace csp`); `cpu` is the MSP (`show cpu`,
`break cpu svc`, `show cpu history`); a bare address is main storage.
`break list` shows every kind; `break clear` clears every kind; `break
clear cs [a]`, `break clear csp[:c0]` and `break clear cpu` clear one kind.

Rules: every condition stop is the usual one status line and `step` or
`start` goes on, as from `break cs`. With none of these set, the CSP's loop
pays one flag test per instruction; the setup run is timed before and
after (17.7).

**No `step until`.** `step` (17.5) counts; "until" is a breakpoint. A
condition plus `step <large>` does it, and a second way to say the same
thing would be a duplicate form.

**As built.** The report line of a CSP breakpoint or condition is
`break cs 0003 (loop): 3 instructions, level 0, SRC 0000, MAR 0003, WR ...`
(the running level's WR0-7; for a condition after the instruction, before
it for an address); an I/O condition adds the operation:
`break csp io 00: IOL 00 m 0 value 00 at cs 0001, ...`. A condition stop's
status line ends `stopped: break csp src change after cs 0001`. The MSP's
report is `break 0000: n instructions, IAR ..., XR1 ..., XR2 ..., ARR ...,
PSR ..`. A `trace io` line is `io    csp 0000000001 0 0001 IOL   00 0 00`:
processor, count (as in `trace csp`), level, instruction address,
mnemonic (IOL, IOS, IOCL, IOCS, SILSB, JIO, IOBOC, RDM/WTM/RDCS/WTCS),
device, modifier, the byte moved (1/0 for a condition). The value of a
sense is read back without the operand parity check, so tracing never
raises a check. The ring is 65536 entries a processor, allocated the
first time `trace history` is on; turning it off keeps what it holds.
`show csp history` marks a level change with `-- level n`. `hot` counts
the ring, so it answers "where is it spinning" for the last 64K
instructions. Symbols: `name` at the address, `name+off` up to 3FF words
after it; `break cs`, `break clear cs` and `dis cs` take a name for an
address. The debug state of the CSP/I (conditions, symbols, history)
carries over a power-on, as its breakpoints do. Tests:
`tests/MicrocodeDebugTests.cpp`, the cases after "section 17.6".

### 17.7 What the additions cost

Every new hook is one test of a flag the CSP or the MSP already holds:
`debugActive_` after each CSP instruction, `ioObserved_` after each I/O
instruction, `trace history` in the MSP fetch, and a non-empty list before
`break cpu` looks at a self-stop. With none of them set, the run loop does
what it did before.

The measure is the first 300 million CSP instructions of a Configure-Customize
run from IPL. The host is shared and noisy, so the three builds ran in
interleaved rounds, and the best of three counts:

| build | best of three |
|---|---|
| before the additions (the merged `step N` build) | 25.03 s |
| with the additions, all off | 24.78 s |
| with the additions, `trace history` on | 27.28 s |

All off is within the noise of the build before them. The history ring
costs about 9 % while it is on. Event breakpoints run on the same path,
but they were not timed separately.

### 17.8 Worked example: finding a halt's cause with history, svc breaks and watch cs

A real case from milestone 3, told with made-up addresses and values. The
chain is what matters: each step's tool narrows the question for the next.
Nothing here is IBM code.

1. **The stop.** A run ends `stopped: processor check halt (BEA3) at
   cs 2A00` with SRC 1234. `trace history` before the last `step`, then
   `show csp history 60`, shows the last instructions: a level 5 entry
   (`-- level 5`) right after the MSP stopped itself, then a path that
   reads MSP registers (RMPR2), moves a register into LSR 0B (the SRC) and
   halts. So the microcode is reporting something the MSP asked for.
2. **What did the MSP ask?** `break cpu svc report` lists each SVC the
   MSP made, with Q, R and its IAR. The last one before the halt is
   `SVC at 5000 (op F4 Q 0E R 01)`, and `show cpu` at the halt shows XR1 =
   1234. The MSP program chose the code; the microcode only posted it.
3. **Why did the program give up?** `show cpu history 400` shows the MSP
   path before that SVC: another SVC (Q 0D) returned, a status byte at
   00(XR2) was compared with a few values, and the error branch was taken.
   `break 4100` at that compare and `dump` of the status block show the
   status (an "S", not found) next to the name the program asked for.
4. **Where did "not found" come from?** Back on the CSP: `show csp
   history 1600`, stopped at the compare, covers the whole second SVC.
   The status comes from a word in control storage. `watch cs 0123` shows
   which instruction stores the error code into it (`at cs 3500`).
5. **Which check failed?** `break cs 3456` (the error branch) and `show
   csp` there give the registers: the check rejected a disk address of
   sector 0, taken from a table in control storage. `dump cs 0200 20`
   shows the table: good entries, then a run of repeating bytes.
6. **Where did the table come from?** `trace disk` over the second SVC
   shows the diskette reads: clean results, but the sector the table is
   built from was read into main storage by a cycle steal. Repeating bytes
   in the table mean it was built from bytes the read never wrote.
7. **The cause.** The read had landed elsewhere: an MSP register-pair
   write had set the CMR to a stray byte, which turned the cycle steal's
   address translation off (an emulator bug, fixed in the MSP register
   rules). With the fix, the same chain shows a good table entry, the
   second SVC returns 00, and the program goes on to the next diskette.

Each step used one existing command. Before section 17.6 the same answer
took a 70 MB trace and a set of grep scripts.

## 18. Milestone 3: the attachments

`set machine csp-attachments default|slca-e|none` (config key `csp_attachments`)
says which cards are on the microcode CSP's channel. There is one rule for
every card:

- `default` is the model's standard set. On the 5362 it is the data storage
  attachment at B0, with whatever drives the machine has, and the work
  station controller at C0. A real 5362 always has both. A 5362 with 60 MB
  drives also has data storage attachment 2 at A0 (section 18.6).
- `slca-e` is that set and the communications line card at 40 (section 18.12).
- `none` leaves the channel empty. The `csp_ros_5362` gate uses it, so its
  ROS run touches no card.

`save config` writes the setting when it is not `default`, and completion
offers both values. The cards are built again at each power-on, in their
power-on state.

The channel's card interface (`CspAttachment` in `Channel.h`):

- `advance(clockTime, cspInstructions)` gives a card the guest time and the
  number of CSP steps since the last call. The data storage
  attachment works by the clock; the controller processor runs by the
  count.
- `nextDue()` is the guest time from which the card needs `advance` again.
  The channel does not call the card before then, and keeps what
  `interruptLines()` last said. Nothing else may change the card or its lines
  by itself: a card that cannot promise that answers 0, always due, which is
  the default.
- The channel asks every card again at the instruction after any I/O to a
  card, and after `Channel::askAll()`. The run loop calls that at the start of
  each run, because the host may have changed a diskette, a cartridge or a
  line in between. Code that changes a card in any other way has to call it.
- An event stays at the instruction it was at when every card was asked at
  each one.
- A line that is up sets its level's request latch at every instruction,
  whether its card was asked or not.
- `passSteps(steps)` tells a card that counts the steps how many went by
  while it was not due. The channel calls it before an I/O to the card, before
  a checkpoint and at the end of a run.
- `working()` says whether an operation the guest started is under way, for
  the idle machine (section 22.4).
- `steadySense(m, value)` says whether an IOS has no effect and its answer
  stays until the card settles the processor (section 22.2).
- `noteTime(clockTime)` tells a card the time without asking it. The channel
  calls it before a checkpoint, for a card that saves its own clock.
- `Channel::nextDue()` is the earliest time of all the cards.
- A card whose line falls resets the latch itself, through
  `CspChannelHost::resetInterruptRequest`. That is the device resetting its
  request.
- `describe()` gives the card's lines for `show csp`.

| Card | Due |
|---|---|
| data storage attachment | at its time-out, or when its first device is |
| diskette | when the data command in progress ends |
| fixed disk | never by itself |
| 6157 tape | at the drive's next event |
| line card | at its first timer, bit or modem event |
| bus coupler | always while the CSP/I runs or is ahead; else, or while the CSP/I sleeps (section 22), at the CSP/I's or the adapter's next event or a paced op end |
| adapter, on the CSP/I's channel | at the 1-ms timer or the next event of a chain |
| coupler, on the CSP/I's channel | always while it requests level 5 and that is enabled; else never by itself |

### 18.1 Data storage attachment and diskette

The 5362's data storage attachment is a card at B0 on the microcode CSP's
channel. Its device 6 is the diskette (DT-10a). The code is in
`src/Processors/Microcode/Attachments/`:

| Class | What it is |
|---|---|
| `DataStorageAttachment` | the card. It holds the select byte (IOCL 0) and the device register window (IOCL/IOCS 1). It also holds the block counters and buffers (IOL 0-2, IOL 8), cycle steal, the per-device interrupt enables (IOCL 8), the level 1 routing (IOCL 9), the diagnostic requests (IOCL D), the time-out timer (IOCL A) and the check bits (IOCS B). Devices plug in by number through `addDevice` |
| `StorageDevice` / `StorageDataPath` | the seam between the card and a device. A device has registers, a request line and time. The path moves bytes between the card's buffers and storage, and ends the transfer |
| `Dlc6Diskette` | device 6, the DLC 6 diskette card: registers C1-CB, the stepper phase, the at-speed and wrap logic, and the bytes to and from the controller |
| `FloppyController` | a uPD765-style controller: the command, execution and result phases, the commands the ROS and diagnostics use, and its interrupt |
| `DisketteMedium` | an ID-addressed view of `devices::DisketteDrive`. It holds the wrap's scratch tracks; `storage::DisketteBackend` holds a track formatted in a layout the image does not have |

The channel side, in `Channel.h`, is what any attachment gets:

- `CspChannelHost`: guest time, the reset of a level's request latch, the
  LSRs, and cycle steal into control storage or main storage.
- `CspCycleStealPort`: `MspBridge` resolves main storage addresses for it,
  real or through an I/O ATR group.
- `CspAttachment::advance`, `nextDue` and `interruptLines`: the channel calls
  them before an interrupt sample, when the card is due.

The work station controller (18.2) uses the same interface.

**Configuration.** With `set machine csp-attachments default` the 5362
gets the card at B0. Its diskette device is the machine's diskette drive,
so `attach diskette0` mounts the diskette the ROS reads. With
`csp-attachments none` the channel is empty, as the `csp_ros_5362` gate
needs. `set machine ipl-source diskette` sets the panel's IPL status byte
to 20, and the ROS takes its diskette path. `trace disk` logs the card's
loads and senses, the bytes to and from the controller, each command as it
executes (with the transfer length the counters give it), its end (the
seven result bytes and what the transfer had left) and each cycle-steal
block. `show csp` lists the card, the
diskette card and the controller under `channel:`.

**How far DSKT01 gets.** With the 5362 ROS, diskette IPL, and DSKT01 5.00
or 5.10 (as a flat image then; the `.IMD` itself mounts now, see below),
the ROS gets through the following:

- the card's tests: DPC parity, diagnostic and forced requests, the
  timer;
- the diskette card's register, stepper and speed tests;
- the wrap tests: format, write and read, MFM format and read ID.

It then loads the IPL program from cylinders 1 and 2 into control
storage and starts it. That program reads the MSP test modules from
cylinders 2 and 7-9 and enters them. From there the run is the MSP test
suite's business, not the diskette's. At about 24.3 million CSP
instructions the suite stops with a processor check halt. The step that
expected the test to post its own code found the code unchanged. Track A
reports that these tests need bridge rules (the PSR load, WMPRB with
R1 = R2, MSP-register parity).

With the deleted-data marks, the timer restart, the control-mark status
and the rotational timing (2026-12-26), DSKT01 5.10 mounted as its `.IMD`
still stops at the same place: processor check halt at 02AB, SRC DC10,
after 24 243 184 CSP instructions (24.32 million before; the sectors now
come round sooner than a whole turn). The flat image gives the same count.
With the MSP-test rules (section 18.4, from their branch) merged in, the run gets
through to the next halt at 02AB, SRC DD30, after 334.3 million
instructions, where those rules alone stop too. The diskette rules are
there for the module loader that comes after the MSP tests.

On top of the MSP-test rules (2026-12-26, track B3), DSKT01 5.10 got past
the halt at DD30 to SRC DFFC (340.01 million), A000 (342.26 million),
CF01 and the probe of the controller at C0 (342.29 million). The module
loader then read every sector twice, READ DATA and then READ DELETED
DATA, one turn each, over the whole diskette, and stopped in a processor
wait with SRC A001 at 917.29 million instructions. In that loop the
time-out timer showed as running but never ran out. It was not stuck: the
supervisor starts it again for every read, and each read ended within a
turn, well inside the timer's second. The block counter, the end of a
multi-sector command and the sector's 0.8 of a slot (below) fix the
loader. The run now stops in a processor wait with SRC 1941 at 344.95
million instructions, after the supervisor has gone on to the fixed disk,
device 1, which the card does not have yet (track A: the 21ED adapter,
parked for M3b). After an IOL 7 reset, its first read of device 1's
register 00 (select 20) gets the DPC parity check (IOCS B 21), and the
supervisor halts. Getting further needs a device 1 behind the card that
passes the adapter tests DSKT01 runs next; the research model does not
get through them either yet.

**The customer setup (IPL option 1000).** DSKT01 5.10 with `set machine ipl-option 1000` runs autoconfig's device walk. On the diskette entry it runs the diskette segments one by one, and any failure halts with SRC CFD2. Attach the `.IMD` without `ro`: a setup segment wants a write-enabled diskette, and the setup later formats and writes the diskette's cylinder 76. Those writes stay in memory. With the rules below (2026-12-26), every diskette segment passes: drive status, speed, stepper phases, head-wear counter, the wrap format, write and read, the scan, and the label read. The supervisor then loads its next modules. At 424 million instructions the supervisor loads the work station controller's code from the diskette into the CSP/I, 2048 bytes a block, and starts it at 426.37 million. The controller waits about 15 seconds, scans every port and address with a poll, and answers the supervisor's first command at 452.0 million (section 18.2). With the default option 0000 the run still ends at SRC 194F after 469.25 million instructions, with or without `ro`.

**Choices.** The grades are as in section 2.

| Choice | Grade | Why |
|---|---|---|
| Panel sense 7 bit 20 selects the diskette path | INFERRED | the ROS's probe takes C0B0 with it. The research emulator does the same |
| A data command executes one revolution (166.7 ms) after its last byte. All its data moves at once, then the interrupt is raised | ASSUMED | the ROS waits for the interrupt and never times the transfer |
| On a diskette that turns, READ and WRITE DATA (deleted or not) end once their first sector has passed the head. The track turns once every 166.7 ms from time 0, and sector k of n passes from k/n of a turn. The command waits for its sector and then for the sector to pass. The wrap, READ ID, FORMAT and a sector the track does not have keep the fixed turn | INFERRED | the diagnostic diskette's module loader reads its sectors one at a time, under a time-out shorter than a turn. The ROS's and the diagnostics' wrap tests time their commands by the fixed turn. The test "read data moves a track's sectors ..." waits for R2 to pass instead of a whole turn |
| A sector takes 0.8 of its slot of the turn to pass the head; the rest is gap. A read issued within about a millisecond of the last one's end catches the next sector | ASSUMED | the module loader reads R, R+1, ... with one command each. With a whole slot per sector every read missed its sector and waited a turn. The test "a read issued just after the last one ends ..." |
| A multi-sector READ or WRITE DATA ends on terminal count with a normal end naming the next sector. After the track's last sector (R = EOT) that is the next cylinder's R1, or side 1's R1 with the multitrack flag on side 0. At R = EOT with transfer left, the multitrack flag on side 0 goes on at side 1's R1; otherwise the command ends abnormally (ST0 40) with ST1 end of cylinder (80), the result naming R = EOT | HIGH (the uPD765 and MAME's upd765 behave so) | the diagnostic diskette's supervisor re-reads sector EOT whenever a result comes back with R = EOT. Before, every end was normal with R = EOT at the end of the track. The test "a multi-sector read ends on terminal count or at EOT ..." |
| IOS 0 is the block counter: IOL 0 loads it with the blocks less one, and each 128-byte block (or part of one) a device moves by cycle steal counts it down; it reads FF once all have moved. The buffer move (IOL 8 40) does not count it. IOS 3 stays IOL 0's low three bits | INFERRED (one program) / ASSUMED (the buffer move) | the diagnostic diskette's supervisor takes 80 x (IOS 0 + 1) as the bytes a read did not move, unless IOS 0 is FF, and reads those sectors again. With IOS 0 reading back IOL 0 it re-read every sector with READ DELETED DATA and walked the whole diskette for about 575 million instructions, then stopped in a processor wait with SRC A001. The test "dsa: IOS 0 is the block counter ..." |
| A transfer that starts again with no IOL 0 since blocks moved continues from the block counter: it moves what the counter has left, (counter + 1) blocks of 128 bytes, and nothing once the counter has gone past zero. A new IOL 0 gives the whole count again. The state (blocks moved, past zero) is per buffer and in the checkpoint since version 52 | `DataStorageAttachment::transferLength`, `countBlocks` | INFERRED (one program) | SSP reads the label track of its install volume 05 four records at a time; its first deleted record ends READ DATA with one block left, and the microcode goes on with READ DELETED DATA without loading IOL 0. With the whole count again it read on past the end of the track's first side and failed there (SYS-3900); with what is left it reads the volume to the end. Volume 02's deleted record falls where the count runs out, so it never needs the rule |
| The time-out timer runs out 1.0 s after IOCL A | ASSUMED | the ROS only checks that it does run out |
| Every IOCL A 01 starts the timer again, even while it runs. IOCL A 00 stops it | INFERRED | the diagnostic diskette's supervisor arms the timer for each operation with no IOCL A 00 between. With the first start kept, the timer ran out in the middle of a read (IOCS 8 80, IOCS B 81) and the recovery ended in SRC 1D0F. The ROS and the diskette's earlier code arm it once, so both readings fit them |
| IOCL D loads the diagnostic requests (bit 01 is not kept). IOCL 6 80 also clears device 0's diagnostic request | INFERRED | the forced-interrupt test needs C4 00 to drop IOCS 8 after IOCL D FE and then 00 |
| A register read of a device number with nothing behind it sets the DPC parity check (IOCS B 20). IOCL 6 08 clears it. A read of the diskette card's registers (select C0 and up) never sets it | INFERRED | two programs fix it. The ROS resets the check, reads select 00 and must see 20. The diagnostic diskette's supervisor resets it, reads select C4 and must not. Track A's reading is a one-shot armed by IOCL 6 08 that only a read below C0 takes. Both readings pass both programs, so SIM/36 keeps its own. They part only on a read of device 1-5 with something behind it, which the 5362 does not have yet. The test "dsa machine: a register read of an empty device number ..." runs both programs |
| In the wrap (CA 80) the drive reads as at speed when the diagnostic index pulses come in the nominal window. Outside the wrap it reads as at speed when the drive is on (CA 10) with a diskette in | INFERRED | the ROS's speed test |
| In the wrap the controller works on scratch tracks and never on the mounted diskette | INFERRED | the wrap test formats and writes cylinder 0; on the real card that never reaches the drive |
| A FORMAT TRACK outside the wrap in the image's own layout (records 1 to n under the physical cylinder and head, the size, count and density the layout gives) fills that track of the image. Any other track is held in memory and answers in the image's place. Once cylinders 1-74 are all held in one known layout, on both heads, the image is rewritten in it and resized, and nothing is held any more | own design | a flat image has one layout, and SSP's INIT formats every cylinder alike (77 of them, both heads, FORMAT and FORMAT2). Until the last primary track the image is untouched, so an interrupted format loses only the held tracks |
| A rewritten image keeps cylinder 0 unless it was formatted too, and spare cylinders 75 and 76 that were not get the fill F6. A diskette that was never formatted needs cylinder 0 formatted as well | ASSUMED | a real diskette would keep the spares' old tracks, or have none; a flat image cannot |
| Held tracks and the data marks written to a flat image go into the checkpoint (version 55), with a capture's content and layout. They are gone at eject, detach, `reset` and `quit`, which name what is lost; `export diskette0 <file.imd>` writes the diskette with both | own design | a flat image has no data marks |
| FORMAT TRACK on a write-protected diskette ends with ST0 40 and ST1 02, and with no diskette in the drive with ST0 48. An image the host does not write gives ST1 02 as well | the uPD765 / ASSUMED (the host failure) | writes already did this; a format succeeded in memory |
| An ImageDisk capture (`.IMD`, known by its signature) mounts from memory and keeps each sector's data mark. Inserted read-only it is a write-protected diskette; inserted read-write it is write-enabled, and its writes (and the marks they give) change only the copy in memory, never the `.IMD` file, and are gone at eject. A flat image file has no marks: on 8-inch media the label cylinder's records that start with `D` (deleted labels) take the deleted-data mark at insertion (`DisketteBackend::deletedLabel`, the native diskette's rule), every other sector is normal data, and a sector written since has the mark it was written with | VERIFIED (the IMD format; the rule on 377 captures) / own design | DSKT01's label track has deleted marks on the unused HDR1 slots, and its loader reads them. `install::ImageDisk` is the one IMD reader; `storage::DisketteBackend` mounts a capture through it. Before, a capture was always read-only |
| SENSE DRIVE STATUS shows ST3 40 (write protected) only for a diskette inserted read-only. The diagnostic diskette in the customer setup is write-enabled | INFERRED (one program) | the 5362 customer setup (DSKT01 5.10, IPL option 1000) runs a drive-status segment on the diskette entry: it resets the controller, issues SENSE DRIVE STATUS away from cylinder 0 and wants ST3 exactly 28 (ready, two-sided), then C4 with nothing but 08. With the capture always read-only it read 68 and halted (SRC CFD2, CS 603A D234). Whether the real diskette is write-enabled or the card does not wire write protect into ST3 is not known; the first keeps `ro` meaning a protected diskette. Run the setup with the `.IMD` attached without `ro`. The test "diskette: sense drive status shows write protect only ..." |
| READ DATA meeting a deleted mark, or READ DELETED DATA meeting a normal one, moves that sector and ends: ST2 has the control mark (40), ST0 is a normal end (IC 00), and R is not advanced. With the skip flag that sector does not move and the read goes on with the next; ST2 has 40 at the end. When the track ends first the end is ST1 80 | HIGH (the uPD765 with skip off behaves so) / INFERRED | the diagnostic diskette's supervisor reads the deleted HDR1 slots with READ DATA. It takes an abnormal ST0 with no error bit for an unknown error (SRC 1D0F). The ROS's read-deleted of the volume label checks only ST2. Before, ST0 was 40; the test of that read now expects 00. SSP's search for a file on a feature diskette sets the skip flag. Without it the search read the first deleted label for ever |
| A controller reset (C5 04) sets the present cylinder to 0 but leaves the head where it is. The card's stepper phases (C9) follow the present cylinder; track 0 in ST3 and the cylinder the drive reads and writes follow the head. A seek moves the head by the steps from the present cylinder; a recalibrate brings both to 0 | INFERRED (one program) | the customer setup resets the chip and then runs two segments with no recalibrate, the head at cylinder 65 where the module loader left it. The drive-status segment wants ST3 without track 0, so the head has not moved. The stepper-phase segment wants C9 08 at once and then the phases of cylinders 1, 2 and 3 after seeks to them; with the present cylinder kept at 65 the first read was 88 and halted (CS 603A D236). The uPD765 datasheet says a reset keeps the specify times, which we read as clearing the rest; MAME's upd765 keeps the present cylinder over a reset. The test "dlc 6: a controller reset clears the present cylinder ..." |
| Taking a diskette out, or putting another in, while the drive turns (CA 10) sets C4 04 and drops 08 until the next write of C4. An empty turning drive reads 04 as well. The latch is in the checkpoint (version 58) | HIGH (04 is stopped or slow, and SSP looks for it at the start of each request) / INFERRED (it stays up once the new diskette turns) | the 5362 reference codes (S230-9002-3) describe SRC 1D0A as not at speed: stopped, slow or fast, or no diskette in the drive. SSP's diskette routine, the same in Releases 2 to 5.1, reads C4 before each request. With 04 on or 08 off it makes the drive not ready until a recalibrate, and writes C4 00 to start the check again. In the wrap the bit stays until C4 is written. Without the latch SSP 4 took a second program diskette for the first one (SYS-1494) |
| A C4 write clears the head-wear counter (C7 and C8's low four bits); C8's high bits stay | INFERRED (two programs) | the customer setup's head-wear segment wants C7 / C8 00 at its start, after the speed segment's index pulses had counted the counter up; only a C4 write (and the card's other resets) lies between. The register test writes C7 and reads it back across a fall of CA 80, so that edge does not clear it. Before, C7 read 39 and the walk halted (CS 603A D237). The test "dlc 6: a C4 write clears the head-wear counter ..." |
| IOCL D 01 (the reset of the diagnostic requests) also clears the diskette card's forced request (C4 10 and 01) | INFERRED (one program) | the customer setup's head-wear segment writes C4 10 and leaves it; the next segment (format, write and read in the wrap), after the walker's IOCL D 00 / 01, reads C4 after each command byte and wants C4 & D0 clear. Before, C4 read 12 and the walk halted (CS 603A D238). The other readings that fit are that C4 10 does not read back, or that the walker's C5 00, IOL 3 or IOCL 6 08 clears it; the register test never writes C4 other than 00. The test "dlc 6: IOCL D 01 clears the card's forced request" |
| The scan started with IOL 8 00: a device-to-storage transfer with IOL 9 bits 30 compares the device's data with a search argument in the selected buffer. The argument is the run of buffer bytes from the first one that is not the delimiter (IOL A) up to the next delimiter. IOS 8 then shows 04 equal, 01 data low, and 02 the hit when IOL 9's condition holds: 30 equal, 10 low or equal, 20 high or equal. IOS A reads the buffer offset of the delimiter that ended the argument until the next IOL 8. The data still go to storage; a scan in step with the serializer (IOL 8 20) does not store them (section 18.5). A scan started with IOL 8 20 is section 18.5's | INFERRED (one program) / ASSUMED (where the compared data come from) | the customer setup's scan segment (WD200 TD240's kind) loads a buffer of delimiters with a 16-byte argument at offset A0, reads a sector of 55 in the wrap with IOL 9 32, 12 and 22 against arguments of 55, 66 and 44, and wants IOS 8 1E, 1B and 1A and IOS A B0 each time. The three conditions are the System/3 disk's three scans. The data are uniform, so which data bytes meet the argument is not seen; SIM/36 takes them from the start of the transfer. A multi-sector scan is judged per sector. Before, IOS 8 read 18 and IOS A the delimiter, and the walk halted (CS 603A D240). The test "dsa: the scan compares ..." |
| C6 80 or 20 makes a data command a write (storage to the controller) whatever its opcode. Otherwise the data go to storage | INFERRED | the diagnostic diskette writes its scratch cylinder 76 with WRITE DATA and C6 60, and IOCL C 06 says storage to device. With C6 80 alone that write moved the controller's data into storage and the supervisor waited. TD238's READ opcode with C6 80 writes, and a format takes its IDs with C6 20. The test "diskette: C6 60 is a write ..." |
| A C2 read after a C1 read that showed the controller had a byte for the processor takes the byte without the C5 02 strobe | INFERRED | the IPL loader reads every result this way. Track A found the same |
| IOL 3 resets the level 4 latch, and level 1 too when a device is routed there | ASSUMED | |
| A refused cycle steal sets the DMA check (IOS 8). Cycle steal sets no SB4 status, checks no address compare and does not sync the MSP | ASSUMED | |
| A main storage cycle steal always goes through the attachment's I/O ATR group (IOCL E 40: A0, else E0), whether or not PCSP bit 80 (CMR 01) has the CSP's own accesses translated | VERIFIED (M-04, §3.4) | the bridge used to apply PCSP to cycle steals too. No program seen tells the two apart: the 5362 customer setup cycle-steals with PCSP on (it read a label as single density only while a 2-byte register write wrongly cleared CMR 01, fixed since). The ROS gate, option 0000 (194F) and the whole setup run the same with it. The test "csp bridge: M-04 an attachment's cycle steal goes through its I/O ATR group ..." |
| IOL 0-2 and the counters they load are one set per buffer, the one IOCL B selects (DK-E6) | INFERRED | the ROS tests the banking only off the diskette path: on a disk IPL of the 60 MB machine it loads IOL 0 under each buffer and reads both back (section 18.6). Every diskette program we know keeps to buffer 1, and DSKT01's counts did not change |
| READ DATA, READ DELETED DATA, WRITE DATA, WRITE DELETED DATA and READ ID in the other density than the track's recording end after two index holes with ST0 40 and ST1 01 (missing address mark). The image's tracks are recorded as the S/36 formats lay them out: the 8-inch label track (cylinder 0, head 0) and 128-byte tracks in FM, every other track in MFM; a track the guest formats is recorded as its FORMAT TRACK said. Not in the card's wrap, and not on an unformatted 5.25-inch track, whose recording is not modelled | `FloppyController::wrongDensity`, `DisketteMedium::doubleDensity` | INFERRED (the chip's rule: uPD765 data sheet, read sequence; the 8-inch layout: the DSKT01-03 captures record each track's mode, label track FM 26x128, the rest MFM) | seen once: with the CMR pair fault (18.4), Configure-Customize took its second diskette for a single-density one and read cylinder 1 in FM, which succeeded. No guest is known to depend on the rule in a correct run |

### 18.2 Work station controller

The work station controller is the card at C0. It has three parts:

- the **bus coupler** (`BusCoupler`), the system CSP's (CSP/S) side of the
  card;
- the **controller processor** (`ControllerProcessor`, the CSP/I), a second
  `CspCore` with its own 64K-word `ControlStore`, `CspState`, channel and
  processor control;
- the **twinax adapter** (`TwinaxAdapter`), the CSP/I's device C0, which
  reaches the stations through `TwinaxStation.h` and
  `MicrocodeControlProcessor::twinaxCabling()`.

The CSP/I's own channel has two cards: the coupler's controller side at F0
and the adapter at C0. The controller code is not part of SIM/36. The CSP/S
loads it from the diskette into the CSP/I by cycle steal.

**Interleave (deterministic, no host thread).**

- The CSP/S's IOCL 1 20 (start) runs the CSP/I at once. It stops when the
  CSP/I waits (processor load F,E), stops, or has run `kStartBudget`
  (200000) instructions.
- If the CSP/I has stopped or is waiting, the CSP/S's clock moves on by the
  instructions it ran: the CSP/S waited for it.
- If the CSP/I is still running, it is that many instructions ahead. After
  that it runs one instruction per CSP/S instruction from the channel's
  advance, once the CSP/S has caught up.
- A wait ends at the next start.

**Debugging.** The CSP forms of section 17 take a processor selector after a
colon; there is no new verb:

| Form | For the CSP/I at C0 |
|---|---|
| `dis`, `dump`, `poke`, `findmem`, `watch`, `break`, `break clear`, `save main`, `load main` with `cs:c0` | its control storage; messages say `cs:c0 aaaa` |
| `show csp:c0` | its status line, the coupler's line, then the same register view as `show csp`, and its channel's cards |
| `set csp:c0 lsr<nn>\|mar\|bar <hex>` | its registers |
| `trace csp:c0` | its instructions, in the `csp` trace format, tagged `csp:c0` |
| `show csp` | adds one status line per controller processor and a line per card |
| `break list`, `watch list`, `watch off`, `break clear` | cover every processor |

- A CSP/I breakpoint stops the run as a CSP breakpoint does. The status
  line reads `stopped: CSP/I C0 breakpoint at cs aaaa`. `step` or `start`
  resumes both processors.
- Breakpoints and watchpoints on `cs:c0` carry over a power-on.
- A selector with no controller processor behind it is refused, and so is
  `cs:c0` with `csp-attachments none`.

**The rules, graded.** These are written from the research's specs
(bus-coupler BC, controller-processor CP, workstation WS) and our own
tests. The bus coupler's self-test behaviours (the buffers and counter,
the request latch, the cycle-steal pointer rules, the program load and
start, Equal after reset) and the adapter's reset, latch and poll tests are
re-expressed in `tests/BusCouplerTests.cpp`.

| Rule | Grade |
|---|---|
| The coupler answers C0 and the F0 initialisation broadcast. The broadcast is ignored and senses 00 | INFERRED |
| IOS 3 (the selected controller register) reads 00 | ASSUMED |
| Processor control: IOCL 1 80 resets and holds the CSP/I (PCR Equal on, LSR 14 = 0); 20 without 40 starts it; two or more of 80/40/20 together select a register and do nothing else | INFERRED |
| IOCL 1 80 also resets the adapter card: its enables, requests and any answer still on the line go. The 1-ms timer's latch stays; only the adapter's own reset (IOCL F) clears it | INFERRED (the latch: a coupler test on DSKT01 reads the latch after IOCL 1 80 and stops if it is clear; with everything else cleared the tests pass. The rest: the work station controller's start-up code enables interrupts, then clears its registers, the level 3 address with them, and resets the adapter only after that. A poll in flight at the reset otherwise interrupted it with no address set: SRC 1C00, or a stop at SRC 1111, now and then at an IPL from a running system) |
| Cycle steal: the CSP/S's address register is interrupt level 4 (tag 40: level 3) WR 4 + tag bits 30. Tag 08 means control storage, moved by words (+ceil(n/2)); otherwise main storage, moved by bytes. Count high 08 moves nothing. Nothing moves on the machine-check level | INFERRED |
| A block to or from main storage, from either side, is a cycle steal through the I/O address translation registers, group E0, as an attachment's is; it does not use the CSP's own storage path. Register mode is unchanged | INFERRED (group E0: ASSUMED as the only group) | the Reload's work station write: before the CSP/I fetches the screen data, the CSP/S writes one I/O translation register of group E0 so that a logical page maps the real page holding the data stream, and loads the coupler's address register with an address in that logical page. Read untranslated, the address held zeros: the controller sent an empty screen, answered with an error status, and the CSP/S failed the request and halted with SRC 304C at 508.94 million instructions. The setup's controller load still works, its translation being one to one |
| A block's count is eleven bits, and a count of zero moves the full 2048 bytes, from either side | INFERRED (DSKT01's customer setup loads the controller code from a 2048-byte main storage buffer and starts every block with count high 80 and IOCL 2 00; with a zero count nothing reached the CSP/I) |
| The CSP/S's IOCL 7 raises the CSP/I's conditions in reverse bit order: 01 sets 10, 02 sets 08, 04 sets 04, 08 sets 02. For 01, 02 and 04 that is the condition the same bit of the CSP/I's IOCL 6 resets. 02 is "a new command for the controller" | INFERRED for 01 and 02 (the controller code's idle loop tests its IOS 2 for 08 and 10, handles 08 as the new command the setup posts with IOCL 7 02, and resets it with its IOCL 6 02; 10 answers IOCL 7 01 and is reset by IOCL 6 01); ASSUMED for 04 and 08 |
| A block the CSP/I starts: the direction is count-high bit 40, the target is tag bit 08, and its address register is LSR 14 + count-high bits 30 | ASSUMED (generalised from the research's cases) |
| A block the CSP/S starts moves LSR 14 when it goes to the CSP/I or to main storage | INFERRED |
| The op end of a CSP/S-started block follows the pacer (IOL 4). A CSP/I-started block's op end is at once. It reaches the CSP/S (IOS 2 bit 80) only with tag bit 02 on, whatever the direction and the target; with bit 02 off the block ends on the CSP/I's side alone, and the CSP/I raises condition B (its IOCL 5 08) when the CSP/S is to look | INFERRED (no manual names the bit; it fits every CSP/I-started block found in the 5362's R5.1 controller programs. The running work station controller uses tags 45, 49, 59 and C9: bit 01 on, bit 02 off. It then waits for its own op end, and raises condition B after an answer. The coupler tests use 3A and 3E: bit 02 on, and the CSP/S waits for op end. The coupler's interrupt test uses 39 and wants the CSP/S's IOS 2 without op end. The communications controller's storage dump, read but not run, has both in one routine: 35 for a block it waits for itself, 36 for the last one of a request, 37 for the only one; the CSP/S's side waits for one op end a request, though these blocks go to main storage. The work station controller's own storage dump uses 44, neither bit, and neither side looks at op end: both watch their address registers. So bit 01 may be the CSP/I's own op end in the same way; that half is not modelled, the CSP/I always sees op end. Two other rules were tried. Op end for every block into control storage failed: it woke the CSP/S for a tag 59 answer before the CSP/I raised condition B. When the CSP/I's interrupts held it up for longer than the CSP/S needs, one answer gave two attentions, and the CSP/I took the second as a failure: SRC 1C01. "No op end with bit 01 on" fits all but tag 37. Op end on the controller's command fetch or on its blocks into main storage gives the same SRC 1C01, at 508.97 and 526.6 million instructions of the Reload) |
| Transparent mode (IOCL 5 10) sends every command to the card DB1 named. For C8 that is the adapter. For any other value every command but IOCL F gives CEB 40 and a machine check; IOCS gives CEB 20. IOL E leaves the mode | INFERRED |
| SILSB answers 80 >> (IOCL 3 bits 07) while the line is up; in transparent mode the line is the adapter's requests | ASSUMED (transparent part) |
| The master enable (IOL 6/7 bit 01) gates the line that sets the CSP/S's level request, not the request itself. Masking it on the request's level does not end the level: the level ends when the request latch goes (IOL 3, IOCL 0, IOCL 6 02), so a handler that masks and then issues IOL 3 runs to its IOL 3, and a request reset there does not come back when the enables are turned on again | INFERRED (the work station controller's coupler test on DSKT01 masks before IOL 3 and fails with a stale request otherwise; the research's T6103 rule that a masked request does not interrupt still holds) |
| One op end latch serves both sides: the CSP/S's IOCL 6 80 clears the CSP/I's IOS 2 bit 80 as the CSP/I's IOCL 6 80 clears the CSP/S's | INFERRED (DSKT01's controller tests leave a CSP/I-started block's op end behind, and the next test's CSP/I program expects its IOS 2 without it after the CSP/S has reset op end) |
| A SICB with no flags takes its data from main storage only for an odd IOL 8 select with bits 30 off (01, 03). With bits 30 on (30-33) it ends the chain, as for an even select, and the chain register stops past it | INFERRED (the research's one main-storage case uses 01/03; DSKT01's console tests run one write chain with selects 30-33 and expect the same end address from all four) |
| In diagnostic mode a SICB chain wraps inside the adapter: every byte fetched for the chain from its first word on (the blocks' two words and their data) goes out and comes back. A receive block stores the next `count` bytes of that stream after itself; a block without the receive flag carries `count - 1` data bytes. The count is nine bits, word 0 bit 01 the ninth. No station sees it, nothing times out, and op end is set inside the IOL 8 | INFERRED (DSKT01's console wrap test: five chains, two of 260 bytes compared word for word with what was sent, one of seven bytes, one checked by its end address; the test reads op end two instructions after IOL 8) |
| Unloaded CSP/I storage holds processor-check halts (BEA3), as the CSP/S's does | ASSUMED (the research used zeros) |
| The CSP/I has no main storage processor. Its main storage is a 64K scratch, and the MSP registers read 0 | ASSUMED |
| The 5362's adapter is the direct-SERDES variant (IOL 2/F/7), on both sides | INFERRED |
| A station's answer is stored as its frames' data bytes, in order; address fields are not stored. The count is nine bits, word 0 bit 01 the ninth, as in diagnostic mode. An answer of exactly the count is no check. A shorter one leaves the rest of the room untouched and ends in a length check with a SERDES time-out (the adapter waited for frames that did not come); frames past the count are taken off the line and not stored, again a length check with a time-out. Neither is an overrun. A count past 256 bytes overruns the receive buffer | INFERRED (length check and time-out both ways) / ASSUMED (overrun past 256) | the work station adapter's error-checks test in the 5362's IPL code sends a Read Activate with a count of one for a five-cell read, and a poll with a count of five for a two-frame answer, and expects a time-out, a length check and any check after each; then a poll with a receive of 512, after which it expects an overrun. Without these checks the IPL stopped with SRC CC41. DSKT01's controller code takes byte 2 of a poll or acknowledge answer as the key with a count of 3, and its receive check after every block treats a length check without overrun as a good end, with or without the time-out (a time-out alone is its no-answer path); it reports its error 0A when overrun is set. (An earlier rule, length check with overrun, made its recovery path fail; one before this one let a short answer pass without a check.) |
| A SICB chain is a byte stream: a block is four bytes (port and address, flags, count less one, command), its data bytes follow at once, and the next block starts at the next byte, even or odd. The chain register ends on the word after the last byte used | INFERRED | DSKT01's controller code echoes a typed key with one chain: write control data with one data byte, then load address counter starting at the odd byte after it, write data, end of queue. With blocks rounded to words the echo was never sent. The research's TC23C chain (`0060 0105 / 0000 / 2000 6200`, ending at the sixth word) fits both readings |
| A transmit block's flag 01 is the ninth bit of its data count, as for a receive: flags 21 (61 chained) with count 00 carry 256 data bytes | INFERRED (one program) | after SSP's first sign-on the work station controller's code sends a screen as Write Activates of 256 bytes, each flags 21 with count 00. Taking the count byte alone sent them with no data: the screen stayed blank and the code waited for the station until it gave up on it |
| In diagnostic (wrap) mode the chain is still walked by words, as before | not changed | the wrap tests pass as they are; whether wrap mode packs bytes too is not known |
| Frame time 12 µs, time-out 60 µs, adapter timer 1 ms | ASSUMED (the research's values) |
| The coupler's 4-second and 3-second time-outs and condition T are not modelled | ASSUMED |
| RDCS/WTCS bit 08 to and from the data buffers is handled by the core's byte addressing | INFERRED |
| A CSP/I breakpoint stops the run after the CSP/S instruction of that step | own design |
| The start budget of 200000 instructions | own design |

**The ROS with C0 present.** With no diskette and no disk, the 5362 ROS
never addresses C0 before it stops at its processor-check halt 0424 (SRC
2100). The trace is the same instruction for instruction with and without
the card. DSKT01 stops at 02AB (SRC DC10) in its MSP tests, with or
without the card, and before it touches C0.

### 18.3 Twinax display station

On the microcode CSP the console and every other configured display are 5250
display station models, one `processors::microcode::TwinaxDisplayStation`
each, below the work station controller's twinax adapter. The adapter reaches it through the station
interface in `TwinaxStation.h`. That interface works one message at a time:
the frames of one controller transmission go in, command first, and the
station's answer frames come back. Presence and power belong to the
station; time-outs belong to the adapter. `TwinaxCabling` maps port and
address to a station. The machine (`Machine::plugTwinaxStations`) builds a
station for each display in the definition and plugs it in at its
`port.address` of `MicrocodeControlProcessor::twinaxCabling()`.

**Which addresses are found.** A 5362 has four work station ports. DSKT01's
controller code looks at ports 0 to 3, all seven addresses, and finds a
display at any of them, also on a port with nothing at address 0; it never
addresses ports 4 to 7, so a station configured there is not plugged in
(`EmulatorConfig::servesPort`); the IPL names it, and neither the multiplexer
nor a listener offers it. The setup's configuration screen says the same: 28
work stations supported. Its checkout program (option 1, Work station) draws
the diagram of ports 0 to 3 and addresses 0 to 6, with a D at each display.
A display that answers is identified (0C, 2C, 8C, 88), has its mode set, and is then polled all the time.

**Power.** Every display is switched on from power-on, with or without a
client, as the console is. A TN5250 client only watches and types: one that
attaches is sent the whole screen at the adapter's next timer tick, and one
that leaves changes nothing on the cable. `remove station` takes a terminal
off the cable.

A port can be a cable instead (`TwinaxCabling::plugCable`): the adapter
then gives every message for the port, whatever its address, to a
`host::TwinaxCable`, and no model station is used there.
`host::Twx1Listener` is such a cable over TCP (`set terminal twx1 <bus>
listen <host>:<port>`). Each message goes out as one TWX1 record, first the
command frame with the station's address, the last frame with address 7,
and the client's record is the answer; an empty one, or no client, is a
time-out to the adapter. The exchange happens on the CSP's thread while
guest time stands still, so a slow client never makes the controller time
out; one that has not answered after 5 seconds is unplugged. A real
terminal's timers run in real time, so with `start` each message waits until
its guest time has come on the host's clock (`machine::RealTimePacer`). Only
the messages wait: both processors keep one clock, and between messages they
run as fast as the host allows. A silence longer than 15 seconds of guest time
is waited out for 15 seconds of real time only. By then a terminal has
finished the reset it does when polling stops (2.8 s, then 9 s without an
answer). A client that has just connected gets the same time. `step` does not
wait.
A checkpoint holds no state of a terminal on a cable. One saved with the
built-in console loads on a machine whose bus 0 is a cable, and the other
way round; the controller then finds a station that has just been powered
on. SSP sets it up again; the customer setup program does not (RUNNING.md,
"Twinax terminals over TCP (TWX1)").

`machine::TwinaxDisplayHost`, one a display, shows the station through its
host end: the console attachment for the console, the TN5250 client's
session (multiplexer or the station's own listener) for the others. Each
time the controller polls the station, the host does two things:

- it takes the operator's records off the host end and turns them into
  keys;
- it repaints the rows that changed, as a 5250 Write to Display stream
  through `WorkstationBackend::sendPut`.

So the console log, `show console screen` and a TN5250 mirror client show the
console station's buffer, and only that one's; `show stations` has a status
line for each display. A checkpoint carries every display, but not a client's input that no poll has
fetched: `save snapshot` refuses while there is any. One saved before
a display was there leaves it as it powered on. `trace ws` logs each message
the controller sends a station, `twinax <port> <address>`: the bytes, command
first, the command's name, the answer frames as data@address, and the CSP
instruction count. On the native CSP none of this is built.

| What the operator does | What it does |
|---|---|
| `show console screen` | the 24 rows (27 rows of 132 in the station's wide mode), numbered, with the station's status line (any CSP: on the native CSP it shows the attachment's screen) |
| `show console screen blocks` | the same, with reverse-image blanks drawn as `#` |
| `type console <text>` | queues the scan codes for the text; on the native CSP's console it types into the field under the cursor, as `put console` does at a position |
| `send console Enter` / `PF1`..`PF24` / `Help` / `RollUp` / `RollDown` / `Clear`, a TN5250 client's AID key | reaches the station as that key's codes |
| `send console Attn\|SysReq\|Reset\|Tab\|Backtab\|Backspace\|FieldExit\|FieldPlus\|FieldMinus\|Dup\|ErInp\|NewLine\|Insert\|Delete\|Up\|Down\|Left\|Right\|Print\|Space\|<hex>` | the station's other keys, or a scan code in hex (twinax console only); an unknown name lists them |
| `send console attn` / `send console sysreq`, a TN5250 client's Attn or Sys Req | the station's Attn key, or Shift and Attn |
| typing into the input fields a TN5250 client is given, then an AID key | Tabs to each changed field and the typed characters as keys, then the AID key's codes (below) |

The rules the station follows, and their grades. The command codes and the
poll status layout first came from a public, working twinax controller:
inmbolmie's 5250 USB converter, which drives real 5251, 3180 and 3477
displays. The true source is a real terminal's own code: em34xx runs the
IBM InfoWindow 3477's firmware, and rules settled there are graded
"observed in the terminal firmware (em34xx)". The station is modelled as
that terminal with its 122-key typewriter keyboard. All of it is
described here in our own words.

| Rule | Grade | Why it stands now |
|---|---|---|
| The regeneration buffer holds EBCDIC, with attribute bytes x'20'-x'3F' in cells of their own; x'07' bits all on means nondisplay, bit x'01' means reverse image | INFERRED | the converter writes EBCDIC and attribute bytes straight to the station; this matches the 5250 data stream's attributes (SA21-9247) |
| The station command is the first frame of a message. Its operands and data are the frames that follow | INFERRED | the converter's framing: the last frame of a message carries address 7 |
| Poll status byte: busy 80, line parity 40, outstanding 10, exception 0E, response level 01; the address is in the frame's address field | INFERRED | the converter decodes the poll answer this way |
| Poll status bit 20 changes with every poll answer: plain polls, acknowledges and their bit-40 forms, before and after Set Mode, new answers and repeated ones alike. Other answers (reads) leave it. It starts off at power-on and after a reset | observed in the terminal firmware (em34xx) (every poll answer; reads leave it) / INFERRED (off after a reset) | the 3477 alternated it on each poll answer in every run; its own communications self-test needs it. DSKT01 does not mind it: with it modelled the countdown, the menus and the keys all behave as before |
| Exception status 7 at power-on and after a reset. Set Mode, or Write Control Data with bit 04, clears it | INFERRED / observed in the terminal firmware (em34xx) (power-on status after a reset) | the converter sends Set Mode on exception 7 and resets an exception with control bit 04 |
| A display that is switched on answers nothing for 6.2 s (31 checks of 200 ms), its power-on test; its first answer is one frame, power-on status. SIM/36 does this for `reset station`; at the machine's power-on the displays have been on for a while | observed in the terminal firmware (em34xx) (the InfoWindow 3477, with a saved setup) / own design (the machine's power-on) | the 3477's code sets its line engine running 6.17 s after its reset, and a host that polled it all the time got `0E` with address 7 as the first answer, 6.19 s after it. SSP 5.1's controller code goes on polling (10), then sends 50, takes the power-on status and sets the mode; it reports the station to SSP, SRC-0100 (SRC-0106 when no poll was missed). SSP draws a sign-on panel again by itself, and asks the system console (SYS-7300, options 1 and 3) about a signed-on display |
| Reset (02): the next poll is answered busy, and then the display goes through the same reset as on a quiet line (below): an empty buffer, power-on status, and 9 s of silence | observed in the terminal firmware (em34xx) | under em34xx, the InfoWindow 3477's own code answered the poll after a Reset busy, then ran the same reset routine as for a quiet line, cleared its screen, and answered nothing until its recovery count ran out |
| Command 70 (acknowledge 30 with bit 40) is answered as 30 is; bit 40 resets a line parity error first | observed in the terminal firmware (em34xx) (answer) / documented in em34xx's notes on IBM's twinax attachment manual (bit 40) | the terminal's line hardware runs the same program for every poll-class command (the command's low five bits pick it), and 70 got the same answer as 30. DSKT01's controller code polls the console with 70 about once a second and waits about 30 seconds for an answer |
| Before Set Mode a poll is answered with the status frame alone, with the end-of-message address; after it with two frames, the status with the station's address and then a data frame with the end-of-message address that carries the key, or 00 with none | observed in the terminal firmware (em34xx) | the terminal answered 0E alone, with address 7, before Set Mode and two frames after it; the 5251 maintenance manual says the same of answers after Set Mode; DSKT01's controller code receives three bytes for a poll after Set Mode |
| Command 50 (poll 10 with bit 40) is answered as 10 is: one status frame before Set Mode, two frames after it; bit 40 resets a line parity error first | observed in the terminal firmware (em34xx) | the 3477's line hardware runs one program for every poll-class command, and 50 got the same answer as 10. DSKT01's controller code sends 50 with a one-byte receive when it tries to recover a console that stopped answering; the adapter's length check (§18.2) is what it expects then |
| A poll with the acknowledge bit (30, 70) takes the last answer: its answer is new, the response level changes, and it carries the next key (outstanding status set), or 00 with none. A poll without it (10) means the last answer was not taken: it gets the same key at the same level again. So a key is never lost to an answer the controller set aside | documented in em34xx's notes on IBM's twinax attachment manual (repeat without acknowledge) / observed in the terminal firmware (em34xx) (keys go out one an answer, from the terminal's own key buffer) / INFERRED (level on every acknowledge) | DSKT01's controller code takes a key from an acknowledge's answer, then sends plain polls while it echoes it; with the key given only once, a second key typed at once was lost (track S1). DSKT01 also compares the level bit of each answer to an acknowledge with the last one and gives the console up after twelve answers without a change |
| The first two polls after a Write Activate that brought data answer busy (80); a key waits for the poll after them | ASSUMED (the number) / observed in the terminal firmware (em34xx) (busy for a time, not for one poll) | the 3477's firmware answered every poll busy for 0.5 ms after the data, whatever their number, and was free 0.7 to 1.0 ms after it (1.1 to 1.7 ms with another command queued), the same for 1 and 250 bytes. IBM's 5250 attachment manual allows up to 2.4 ms. How many polls that is depends on the controller's real speed, which is not known. Two is the smallest number that works: Release 3.00's controller code keeps bit 20 of the status for its own "no answer" flag, so it passes over a busy answer with that bit on and polls again. A free answer then makes it send the data again, and it stops with SRC A1C2 or A1C1. A busy time of 2.4 ms was tried and is too short when the other stations are polled in between |
| Keys wait while the exception status is not 0 | ASSUMED | no source says |
| The display watches the line on its own: every 200 ms it looks whether a poll came since the last look. A poll allows twelve quiet looks; each look without a poll uses one up; at the thirteenth it resets, unless it already shows power-on status. So it resets 2.6 to 2.8 s after the last poll. The reset clears the screen, sets power-on status and one-frame answers, and then the display answers nothing for 45 looks (9 s). Only poll-class commands (10, 30, 50, 70) count; before the first poll nothing is counted. SIM/36 runs the looks on the adapter's guest time, which reaches every station before each message and on each tick of the adapter's 1-ms timer. The terminal also tests a flag of its own before it counts; the flag is set once, at the end of its start-up, and never cleared afterwards, so it always holds on line and is not modelled | stated by the user (the reset) / observed in the terminal firmware (em34xx) (looks, counts, silence, what counts as a poll, the start-up flag) / em34xx's hypothesis (the 50 Hz tick that makes a look 200 ms) | the machine's owner: when the host disappears or drops the line, the terminal resets itself as part of recovering. Under em34xx the 3477's code re-arms a count of 12 whenever its line hardware has cleared a polled flag (only the poll program does that), and calls its line reset when the count is used up; the silence ends at a second count of 45. DSKT01's checkout draws each countdown digit only on a display showing power-on status; with this rule 5, 4, 3, 2 and 1 all appear |
| Write Data and Load Cursor (11) takes one data byte, or a count (01-0E) and that many bytes, written from the address counter, which advances; the cursor ends at the address counter. Frames after them are the next queued command | observed in the terminal firmware (em34xx) | the 3477 wrote three characters for 11 03 and three data bytes; with 11 and several characters it wrote the first and reported an exception for the next. DSKT01's controller code echoes a typed key as 11 with the one character |
| Write Immediate Data (1D): its two operand frames are the position, row × 80 + column, high byte first; data frames after them are written there, and the cursor stays | observed in the terminal firmware (em34xx) | the 3477 put a Write Activate's data at the position 1D named and left the cursor where it was; DSKT01's controller code sends 1D with positions 80 apart, each followed by a Write Activate with a row of data |
| Write Activate (01) brings the data of the last write command: its frames are written from the address counter on, and after Write Data and Load Cursor the cursor follows | INFERRED | the 5251 maintenance manual puts the activate commands between a read or write command and its data frames; the converter does not use them |
| Load address counter, reference counter and cursor take a two-byte position, row × 80 + column, high byte first | INFERRED | the converter; the research's TC241 chain loads the address counter the same way |
| Clear sets the cells from the address counter to the reference counter, both included, to x'00'. A reference counter behind the address counter clears to the end of the buffer | ASSUMED (fill, wrap) | the converter clears this range; it does not show the fill |
| Move Data copies the byte at the address counter to the reference counter, both stepping towards the cursor register, which ends the source. It goes one byte at a time, each read after the one before was written, so a null moved one cell along a range clears it. Afterwards both counters are one past the last byte moved, so the address counter is one past the cursor register. A target that would run past either end of the presentation space (2000 at 24 x 80, 3696 at 27 x 132) is cut there, with exception 0A: the move stops at the last position (or at 0 going backwards), the address counter is one past the last byte read, and the reference counter is left at 2000 / 3696 (or FFFF); nothing wraps. With the address counter, the reference counter or the cursor at or past the end (as an overrun leaves them) the move is refused with exception 0C and nothing moves | INFERRED (the direction) / observed in the terminal firmware (em34xx) (byte at a time, the counters after it, the cut, the refusal) | the converter's insert-line and delete-line both fit this rule. SSP clears an area by writing one null and moving it along; copying from a snapshot shifted the area one cell right instead and left stale text on STATUS's screen. Under em34xx (2026-12-28) the 3477 at 27 x 132 scrolled 3300-3431 to 3168 with the address counter then at 3432 and the reference counter at 3300; 3428-3433 moved to 3692 wrote four bytes, raised 0A and left the counters at 3432 and 3696; 3433 down to 3428 moved to 2 wrote 2, 1, 0, raised 0A and left 3430 and FFFF; at 24 x 80, 1998-1999 moved to 1999 wrote one byte and stopped at 2000 with 0A. The handler checks all three registers against the presentation space first. The tests "a 132-position row move ...", "a Move Data whose target runs past either end ..." and "at 24 x 80 a Move Data is cut at position 2000" |
| Read to End of Line queues the cells from the address counter to the end of its row; Read Data (08) queues the one cell at the address counter; 1A, a read with bit 10, queues the cells from the address counter to the reference counter; Read Activate (00) returns what is queued, once, the last frame with the end-of-message address; with nothing queued it returns one 00 frame | INFERRED (end of line, the research's TC241 rule; the empty answer) / observed in the terminal firmware (em34xx) (08 and 1A) | the 3477 returned one cell for 08 and five for 1A over five cells. After Enter, DSKT01's controller code loads the address and reference counters around the option field, sends 1A, and takes the field's cells with Read Activate |
| Write Control Data's first byte is the control byte (hide cursor 80, second frame 40, blink 20/10, reverse 08, reset exception 04, clicker 02, alarm 01); indicator writes set the indicator byte | INFERRED | the converter |
| Write Control Data's first byte with bit 40 says a second control byte follows, so the command takes two operands and the queue goes on after both. The second byte is kept (01 shows the message line, 08 the 27 x 132 space; neither is modelled further) | documented in em34xx's notes on IBM's twinax attachment manual / observed in the terminal firmware (em34xx) | after SSP's first sign-on the work station controller's code sends 05 46 00 then End of Queue. With one operand the 00 was taken as a Read Activate: the station answered a message that wanted no answer and lost the read it had queued |
| The identification reads queue one byte each for the next Read Activate: Read Device ID (0C) a display, C2; the keyboard ID (2C) 02, the 122-key typewriter keyboard; the model ID (8C) 24, monochrome; 4C and 6C 80; 9C, AC, BC, CC, DC, EC and FC 00. The extended ID (88) queues sixteen bytes: the model byte, two bytes all ones, thirteen zero. A second command after a read in the same message is not looked at | observed in the terminal firmware (em34xx) | under em34xx the 3477 answered each of these after a Read Activate, one frame each (sixteen for 88). DSKT01's controller code sends 0C, 2C, 8C and 9C once the countdown is over, and 88 too once it has seen keyboard ID 02; it then reads the typewriter keyboard's codes (below). Before, the station answered all of them with 00 and the controller took the console's keys in another code set |
| Read Registers (1C, and 7C) queues six bytes: the address counter, the cursor and the reference counter, each high byte first | observed in the terminal firmware (em34xx) | the 3477 returned the three counters it had been loaded with, in that order |
| The search for the next null cell (14) looks from the address counter to the reference counter, both included, for a 00 cell: found, the reference counter stops one before it; none, exception 02; a reference counter before the address counter, exception 0C. The search for the next attribute (04) looks from the address counter to the screen's end for a byte 20-3F, the same way, exception 02 when there is none. Neither takes an operand | documented in em34xx's notes on IBM's twinax attachment manual / observed in the terminal firmware (em34xx) (both searches) | SSP's IPL sign-on: when the time field's sixth digit is typed, the work station controller's code loads the address and reference counters with the field's first and last cells and sends 14. Without it the station posted nothing, the code took the full field for one with room and refused the key with operator error 0014, and every key after that went to the error. With it the field fills and the cursor moves on, as on the date field (whose last digit sends no search) |
| Load Shadow Cursor (0F) takes one operand (a row, 0 for none) and the queue goes on after it; the model shows no second cursor | documented in em34xx's notes on IBM's twinax attachment manual (the operand) / own design (not shown) | the work station controller's code sends 0F 00 after Write Control Data with each SSP message; it was counted as unmodelled |
| At 24 x 80 the station's addresses run over a 2000-position presentation space: the 1920 screen cells, then an 80-position message line (1920-1999). A write that runs past 1999 stops there with exception 0A and leaves the address counter at 2000 (see the 27 x 132 row); a read with the reference counter behind the address counter runs to 1999, and the searches run to it. The message line is kept in the checkpoint (version 53) but not drawn, and its attributes govern nothing on the screen. Counter loads at or past 2000 (exception 0C in the notes) are not modelled; a load wraps instead | documented in em34xx's notes on IBM's twinax attachment manual / observed in the terminal firmware (em34xx) (the size) / own design (not drawing it) | after SSP's first sign-on the work station controller's code reads the whole screen back in 256-position pieces, the last 0700-07CF. Wrapping at 1920 the station answered 128 positions, not 208; the adapter saw a length check, the code retried four times, then marked the station and polled it every 100 timer ticks (about 3 s). That is longer than the station's silence watch, so it reset itself and SSP reported it not communicating (SRC 0106) |
| Write Control Data's second byte with bit 08 selects 27 x 132: a 3696-position presentation space (message line at 3564-3695), 132-position rows for Read to End of Line, no clear on the switch. The model keeps and addresses all 3696 positions (checkpoint version 54), and while the bit is on the station's screen is the first 3564 of them as 27 rows of 132: `show console screen` shows 27 numbered rows and `screen 27x132` in the status line, the cursor's row and column count 132 a row, and the console host sends the screen as the native path sends a wide display's: Clear Unit Alternate, then 27 rows of 132 through the console attachment to its TN5250 client unchanged. A client has to negotiate a 27 x 132 terminal type (`IBM-3477-FG`, `IBM-3477-FC`, `IBM-3180-2`); one that negotiated a 24 x 80 type is reported once, as on any display. The attachment's own decoded image stays 24 x 80, so a client that attaches (or is given the image after a checkpoint restore) while the screen is wide gets the whole wide screen again at the next poll. Every 3477 offers 27 x 132, the monochrome one (model ID 24) included, so the station needs no wide or narrow setting: SSP's own configuration of the console decides, as on the native machine | observed in the terminal firmware (em34xx) (a write at 0CE4 refused with exception 0C at 24 x 80, accepted and read back after the switch; 27 x 132 mode records and fonts for all six display types) / documented in em34xx's notes (message line, no clear; the 3477 PAI offers 27 x 132 on every model) / own design (the drawing follows the native wide display's stream) | SSP's CATALOG lists to the display at 27 x 132: new lines at rows 24-25, scrolling by 132-position moves, the prompt at row 26. Wrapping at 2000 scattered the lines, and the prompt's field read back old text, so Enter there was refused (SYS-5568). With it the listing completes and Enter returns to the menu, and `show console screen` shows the listing's columns past 80 and its rows below 24 |
| A write (Write Data and Load Cursor, or a Write Activate's data) that runs past the end of the presentation space writes up to its last position and stops there with exception 0A; the address counter, and after Write Data and Load Cursor the cursor, stay one past the end (2000 or 3696). Nothing wraps to position 0. Write Immediate Data's own data stop the same way | observed in the terminal firmware (em34xx) | under em34xx (2026-12-28) the 3477 at 27 x 132 took 11 03 with three characters at 3694, wrote 3694 and 3695, answered exception 0A, and Read Registers then gave 0E70 for the address counter and the cursor; positions 0-3 kept their text. 1D at 3694 with a Write Activate of three characters did the same. At 24 x 80, 11 03 at 1998 stopped at 2000 the same way. SSP's 27 x 132 listing never writes past 3431, so its screen is unchanged; before, the station wrapped such writes to the top. The test "a write that runs past position 3695 stops there with exception 0A" and "past the screen's last cell comes the message line, and there writing stops" |
| Write Immediate Data (1D) leaves the address counter where it was: its data go to the position it names, but the counter does not move | observed in the terminal firmware (em34xx) / not modelled | under em34xx (2026-12-28) the address counter read 0004 before and after 1D 0E6E and a Write Activate of three characters. SIM/36 still loads the address counter from 1D's position and advances it, because the position has to be kept between 1D and its Write Activate and the checkpoint (version 54) has no place for it. SSP's and DSKT01's controller code loads the address counter before each Write Data and Load Cursor, so nothing they draw depends on it |
| A message can queue several commands: a command with fixed operands (Set Mode, Write Control Data and the indicator writes one; the three counter loads two; Clear, Move Data and End of Queue none) is carried out, and the frames after its operands are the next command. Write Data and Load Cursor goes on after its data. A read, a Write Activate's or Write Immediate Data's data and any other command end the message | observed in the terminal firmware (em34xx) (counter loads, then a write or a read, in one message) / INFERRED (which commands take how many operands) | the 3477 carried out a counter load followed by Write Data and Load Cursor, and two counter loads followed by a read, each sent as one message. DSKT01's controller code sends one command a transmission, so this does not change its run |
| Read Field Immediate (19) takes a position, high byte first, and queues the cells from there to before the next attribute byte (20-3F), or to the end of the presentation space when no attribute follows. The address counter stays. A position on an attribute is exception 02, one outside the presentation space 0C | observed in the terminal firmware (em34xx) (a field, a position on an attribute, the address counter) / read in the firmware's code (no attribute, outside the space) | the 3477 returned the field's four cells, a null included, and its address counter still held the value loaded before. IBM's 5250 attachment manual states the same rules. The setup diskettes of Releases 3 and 4 read their menu options with it, and SSP R3 and R4 their input fields |
| Insert Character and unknown codes change nothing and are counted. 3C, 5C and 1F are not modelled: the 3477 refuses 3C and 1F with exception status 4, and answers 5C with its vital product data | — / observed in the terminal firmware (em34xx) (3C, 1F, 5C) | `show console screen` shows the count; DSKT01 sends none of these |
| 24 × 80 only | ASSUMED | the 5362's console is a 1920-cell display; 27 × 132 waits for a reference that needs it |
| Keyboard: the 122-key typewriter keyboard, keyboard ID 02, in the code set the 3477 sends for it: one code a key position. Digit row 31-3C (1 to 9, 0, hyphen, equals), Q row from 21, A row from 11 (then semicolon 1A, apostrophe 1B), Z row from 01 (comma 08, period 09, slash 0A), space bar 0F, Enter 68 (right of the space bar), Field Exit 2D, Tab (Field Advance) 20, Backtab (Field Backspace) 4B, Backspace 3D, Reset 7E, Attn 7C, Help 7D, Print 6E, Dup 4C, Erase Input 67, New Line 0C, Insert 6C, cursor up 71, down 70, left 72, right 73, Field+ 4D, Field- 4E | observed in the terminal firmware (em34xx) (letters, digits, Enter, Field Exit, Tab, Backspace, Reset, Attn, Shift, F1-F12 checked key by key; the rest from em34xx's own key-by-key table of the same firmware) / documented in em34xx's notes on IBM's twinax attachment manual (the code set, figure 105) | under em34xx the 3477 reported keyboard ID 02 and sent these codes. With keyboard ID 02 answered, DSKT01's controller code echoes the digits, takes 68 as Enter (18 then Enter goes on to the next menu, as before), and takes 3D as Backspace: 9, Backspace, 1 and Enter chose option 1. The 5255 code set the station used before (keyboard ID 00, which the empty answer gave) is gone |
| Shift goes as a key of its own: 57 when pressed, D7 when released, around the shifted key. A key in the upper shift position is sent with Shift around it: Sys Req (Shift with Attn), Delete (Shift with Insert), Roll Up and Roll Down (Shift with cursor up and down) | observed in the terminal firmware (em34xx) | the 3477 sent 57 before and D7 after a shifted key. Letters go unshifted whatever their case. The punctuation in upper shift (`! @ # $ % & * ( ) _ + : " ?`) is what SSP 5.1's controller code echoes for each shifted key of keyboard 02 |
| The command keys: PF1-PF12 are the CMD code 6F followed by the digit-row key's code (31-3C); PF13-PF24 the same in upper shift, with Shift around them; Clear is CMD and 3D in upper shift | observed in the terminal firmware (em34xx) (PF1-PF12, and Shift around PF13) / documented in em34xx's notes (Clear) | the 3477 sent 6F 31 for F1 and 6F 3C for F12 |
| The terminal's key buffer took six keys pressed at once and answered the next poll with FF (keyboard overrun). SIM/36 does not model the overrun: host keys wait in an unbounded queue and reach the station one an answer, as fast as the controller takes them | observed in the terminal firmware (em34xx) (six, then FF; em34xx's own keyboard model may play a part) / own design (no overrun) | a monitor or TN5250 client types faster than a hand; dropping its keys would only lose input |
| After a reset (Reset command or quiet line) the address counter, the cursor and the reference counter are 0 | observed in the terminal firmware (em34xx) | Read Registers after the 3477's recovery returned all zero, though the counters had been loaded before the Reset |
| A TN5250 client is given the input fields of the format table the controller's code keeps in its storage: an entry is the attribute byte's position, the length and the field format word, then any field control words, and a word FFxx ends the table. The controller keeps a block for each station with its port and address in the first byte, the table's address at word 17 and that of its last word at word 19; SIM/36 takes the table of the station's own block. Where no block names a table that fits the screen, it looks for the first table whose fields start after an attribute byte on the screen, run to the next one, and include the cursor. Protected fields are left out. Without a table the client gets the field the cursor stands in, from the attribute byte before the cursor to the next one or the end of the row. When an AID key comes back, each field the client changed goes to the station as Tabs (or Backtab) to it, its characters and, where it got shorter or needs one, Field Exit; then the AID key's codes. Attn and Sys Req arrive out of band and become the station's keys | own design / observed (the table's layout, in the storage of SSP 5.1's, the reload's and the setup's controller code) | a 5250 client sends no keystrokes, only AID keys and fields. With the tn5250 client, OPER, four Tabs, the date, the time and Enter on the IPL sign-on panel reach the main menu |
| A key the controller refuses (the cursor blinks and the input inhibited indicator is on) shows its code on the message line. The client gets the code as a Write Error Code, and its next input goes to the station after a Reset key | own design | a client keeps its Reset key to itself, and the controller takes no other key until Reset. Enter with the sign-on panel's time blank shows 0007 |
| The console host paints whole changed rows; cells holding a 5250 order code are written with Repeat to Address; Write to Display unlocks the keyboard (second control byte 08) and the stream ends with Read MDT Fields, so a TN5250 client can type and sends its AID keys; keys that change nothing on the screen get a repaint of no rows, for the unlock | own design | the attachment's screen then holds exactly the station's bytes |

**Checking against IBM's code.** The test case "twinax station: replay a
frame log and compare the screen" replays a log named by
`SIM36_TWINAX_REPLAY` into a station and compares the result with the
screen named by `SIM36_TWINAX_SCREEN`. Without those variables it prints
SKIP. Log lines have the form `... twinax <port> <address> <hex bytes>`;
only port 0, address 0 is replayed. Such logs come from IBM's controller
code, so they stay in private scratch and never go in either repository.

#### The twinax printer station

A configured printer (`set station <port.address> role printer`) is a
`processors::microcode::TwinaxPrinterStation` on the same cabling, unless its
bus is a TWX1 cable or a port from 4 up, which the controller's code never
scans (the IPL names it, as it does a display or a TWX1 cable there). It is powered on from the machine's power-on, so the
controller's scan of the cable finds and identifies it whatever its output.
`machine::TwinaxPrinterHost` joins it to the printer's output (console,
file, txtout, pdfout, tn5250) through `devices::VirtualPrinter`.

| Rule | Grade |
|---|---|
| Poll answer: one frame (0E, power-on) before Set Mode, then two, the second the printer's status as it is now | DOCUMENTED (5250 product attachment information, 3.5.1.1), VERIFIED with IBM's controller code |
| Status frame: 80 invalid SCS control, 40 invalid parameter, 20 buffers full, 10 print complete, 08 cancel, 04 not ready, 02 end of forms, 01 graphic check. The station uses 20 and 10 | DOCUMENTED (3.5.1.1.2) |
| First frame bit 20: unit not available (the Ready light is out) | DOCUMENTED (3.5.1.1.1.3) |
| Read Device ID answers the family byte of the configured device code in SSP's own device table (PB 20, PG 2C, PD 2D) | VERIFIED (SSP's table; bits 30 = 20 are "printer" in the controller code) |
| Write Data 1E, a free poll, then Write Activate with up to 256 bytes; two receive buffers; print complete goes off until the block is printed | DOCUMENTED (3.5.3, 3.5.5) |
| Invalid activate 04, invalid command 08, overrun 0A; Write Control Data 04 resets them, Set Mode only power-on | DOCUMENTED (3.5.1.1.1.5) |
| A block prints at once, and one poll sees the printer busy with it | ASSUMED (no print speed is modelled) |
| No reset of its own when polling stops, and no silence after Reset | ASSUMED (the display's rule is not documented for printers) |

What the controller code does with the second status frame (VERIFIED live
with SSP 5.1's spool writer): 20 is flow control, no data is sent while it is
on and none is lost; with 00 data goes on, but a page end and a job end wait
for 10; 04, 08 and 80 stop the job until SSP's operator acts. The station
therefore never raises those three for an output that only has to wait.

Without a client (tn5250) the first block of a job waits in the station,
frame 1 has 20 on and frame 2 is 00. SSP keeps the job, and it goes on by
itself when a client connects, also when the client left in mid-job
(VERIFIED live with SSP 5.1). A snapshot carries the blocks that wait.

The setup's work station checkout (option 1 of the checkout menu) lists the
printer, and Enter on the list writes each station's address on it. A 2-byte
CSP write at the CMR must leave the PMR alone for that (section 18.4): the
program checks the high byte of its print buffer's address, which its
`LA q=A1` takes from PACT DIR.

A tn5250 output without a client is a printer that is switched on and not
ready: bit 20 of the first frame is on. It takes two blocks, reports its
buffers full, and prints them when a client connects. An output that
refuses a block (a file that cannot be written) does the same, and is tried
again every second of guest time.

The station does not look into the SCS data, so it reports no invalid
control or parameter. A job ends where it does on the native CSP: at the
controller's Clear, and at the spool writer's end-of-queue stream after a
form feed. `end <printer>` ends one by hand.

`show stations` has the station's status line, and `trace ws` logs its
messages as it does the console's (`twinax <bus> <address>: ...`).

### 18.4 MSP tests on the microcode CSP

After the IPL program, DSKT01 runs its MSP test suite: a driver in control
storage loads one test module after another into an overlay area and runs
it. Most tests drive the MSP through the bridge; some start MSP programs.
SIM/36 runs these on its own MSP in hardware mode, where the research
emulator needs stand-ins. Each rule below came from a test that stopped
the suite. The test is named by the code the driver expects it to post.

| Rule | Where | Grade | Evidence |
|---|---|---|---|
| A CSP load of the PSR (MSP register 40) takes 20/10/08 as given and makes the condition from the loaded 04 and 01 only: 01 on gives 01; 04 on gives 04; neither gives 02. 80/40 read 0. The native model's own PSR load (`loadPsr`) is unchanged | `MspRegisters::loadCspPsr`, used by `MspHardware` | VERIFIED | SY31-9035 10-650; the suite's PSR test (00 / FF / 3C read back 02 / 39 / 3C). SIM/36 had 00 → 04 |
| WMPRB/WMPR2 with R1 = R2 write R1 as it is after the R2 decrement | `CspCore::executeOp4` | INFERRED | the suite's register-write test; the read form already decremented the value read |
| An MSP register access whose address register has a byte with bad parity is an MSP check, PEB 01 alone, and the access does not happen. A main storage address with bad parity stays PEB 1C | `CspCore::executeOp4` | INFERRED (PEB 01: the suite's test; no access: ASSUMED) | the test senses a bad-parity byte in forced even parity mode and expects PEB 01 |
| A 2-byte access (RMPR2/WMPR2) outside the ATRs, the PACTs, the CMR and the PMR names the aligned pair whichever byte's address it uses: high byte at the odd address, low byte at the even one. At an odd address a this is the pair (a, a-1); at an even address it is (a+1, a). This refines the research's R-03 (03-msp-bridge.md), whose evidence is odd addresses only | `MspHardware::readRegisterPair` / `writeRegisterPair` | INFERRED in 60-7F, ASSUMED elsewhere | the suite's ARR test reads 6D:6C back through address 6C, and the research read the IAR at 64 |
| A CSP write to SB6 (46) keeps every bit but 20 (check reset, which acts at once) and 02; both read 0 | `MspHardware::writeRegister` | INFERRED | the suite's status-byte test writes FE and expects DC |
| The CMR (3E) holds 07 only: the CSP's ATR bank and translate. The other bits read 0 | `MspHardware::writeRegister` | VERIFIED (layout, SA21-9436 1-30) | the suite's PMR/CMR test writes FF and expects 07 |
| Register 37 reads ACR1 (3A) with bits 07 off | `MspHardware::readRegister` | INFERRED | the suite writes FF, AA, 55, 00 to 3A and reads each back through 37 without bits 07. What 37 is called and what else it holds is open (the research's B-O3) |
| A CSP write to SB1 with 01 on forces an MSP check: SB2 40 and 02 (02 until a check reset or MSP reset), PEB 01 and the CSP's machine check | `MspHardware::writeRegister`, `MspBridge::takeMspCheck` | INFERRED (effect) / ASSUMED (the bit) | the suite's check test writes 41 to SB1 with checks on, needs the machine-check level and then SB2 4A (08 is the reset value). The research emulator puts the force on 40; SIM/36 keeps 40 as the ATR task group select, which MSP programs use without a check, and takes 01 |
| On the microcode CSP an ATR holds nine bits: a write keeps 1FF of the value, so FFFF becomes 1FF, which protects the page. The machine's ATR format is set to nine bits when the bridge is built; the native model keeps the extended format | `MspBridge` constructor, `MspHardware::atrValue` | VERIFIED (SA21-9436-5 1-30) | the suite writes A5A5 and 5A5A to ATRs and reads back 01A5 and 005A |
| A machine with more than 1 MB holds one ATR bit more, 0200 (width 3FF; all held bits on protects) | `MspBridge` constructor, `MachineState::setAtrFormat` | INFERRED | the suite's storage sizing test writes 0200 to an ATR and takes the 2 MB path only if it reads back; with nine bits a 2 MB machine sizes as 1 MB and the bank test then fails. How a 10-bit ATR protects is ASSUMED |
| A CSP access beyond installed storage sets SB4 02 as well as 10 | `MspBridge::resolveMain` | INFERRED | the suite's bank test counts a bank beyond storage as missing only with SB4 02 (below 1 MB) or 01 |
| A 2-byte access to a PACT register (A0-A7), the CMR (3E) or the PMR (3F) addresses that one register, as at an ATR address: a write takes the low byte, a read gives 00 and the register | `MspHardware::readRegisterPair` / `writeRegisterPair` | INFERRED | PACTs: the suite's walking-bit test over 80-FF writes each address with WMPR2 stepping by one and reads the PACT registers back whole. CMR: DSKT01's I/O code sets its translate mode with a 2-byte write at 3E or 13E whose low byte is 01 and whose high byte is left over (0C from a main storage address, or 00), and starts the MSP again without setting the PMR. The low byte has to reach the CMR: with 0C there translation goes off, and Configure-Customize stops with SRC 2455 (18.8). The high byte must not reach the PMR: with it PACT DIR and PACT IAR lose their 80 in mid-program, and the setup's work station checkout then refuses its own print buffer (CSU-5200, 18.3). SA21-9436 1-29 and 1-30 give the PMR and the CMR as two 8-bit registers. No IBM code was seen to use a 2-byte access at 3F, or a 2-byte read at 3E (ASSUMED alike) |
| A CSP main storage load or store (LM, STM, LMH, STMH) takes one CSP cycle more than a control storage instruction: guest time (timer, I/O clocks) moves on by 0.75 us more, the instruction count and trace do not change | `kCspMainStorageExtraTenthNanos`, `CspCore::executeOp4` | INFERRED lower bound, ASSUMED value | the suite's storage timing test runs 256 x (store, decrement, branch) against the I/O clock and needs at least 45 (or 47) ticks of 16 us, so a store takes at least about 1.3-1.4 us; one extra cycle (1.5 us) gives 48 ticks and passes. No upper bound seen. Track A's 5362 ROS reference with the same rule is unchanged over its whole run |
| Under a main storage prefix the word at EA (register 3) is the aligned halfword holding EA: bytes EA and EA + 1 for an even EA, EA - 1 and EA for an odd one; halfword loads and stores through EA use the same halfword | `CspCore::executePrefix`, `alignedHalfword` | INFERRED | replaces the old EA - 1, EA reading (I-49). The suite's storage test stores a halfword through EA 0001 and reads it back through EA 0000 and must see the same value; with EA - 1 the second read reaches FFFF and faults |
| Under a main storage prefix a byte operation on register 3's low byte works on the byte at EA itself (for an even EA, the halfword's high byte); the high byte selector is swapped to match | `CspCore::evenMainStorageWord` | INFERRED (low), ASSUMED (high) | the same test sets and clears bits in the low byte through EA 0000 and 0001 and then expects the halfword at 0000 to be both bytes it built |
| The CSP's MSP reset (MPLF E,8) requests level 5, as an MSP stop does; the request stays until SB1 10 or an MSP start. SIM/36's own power-on and IPL resets of the MSP do not request it | `MspBridge::resetMspByCsp`, `MspHardware::raiseResetLevelFive` | INFERRED | the suite's level 5 test enables the external level 5 request, resets the MSP, enables interrupts and the level 5 interrupt, and fails unless level 5 comes at once; its handler then writes SB1 10. It also fits the service routine's order (reset, SB1, start; C-03). Whether a reset of an MSP that is already stopped still requests it is the case the test uses; nothing tells the delay, taken as none. The 5362 ROS reference run is unchanged |
| The IAR as the register operand of ST, A and S (Q 10, 20, 40, A3) is the address of the next instruction, as the hardware's IAR has already stepped past the instruction | `MainStorageProcessor::getSelected` (both models) | INFERRED | the suite's register store test stores the IAR from two programs and checks the stored value is the address after each ST; its register add test adds 3 to the IAR to step over a following SVC. Main took the rule for the native model too in #157 |
| ST with Q 00 stores nothing | `MainStorageProcessor::storeRegister` (both models) | VERIFIED | documented in the register tables for ST, A and S (Q 00 is a no-op); the suite's register store test expects the field after Q 00 to keep its old bytes. Main took the rule for the native model too in #157 |
| A and S with Q 00 change nothing, the PSR included | `MainStorageProcessor::addToRegister` (both models) | VERIFIED | documented in the register tables for A and S; the suite's register add test loads the PSR with low, does A Q 00 and branches to its error exit on equal. Main took the rule for the native model too in #157 |
| In the hardware mode, AZ/SZ with like signs add the digit nibbles as they stand in an excess-6 adder: operand 2's digit + 6 (four bits) + operand 1's digit + carry; a carry out of four bits is the decimal carry, otherwise 6 comes off. Decimal digits add as usual; A-F nibbles give the results IBM's test expects | `MainStorageProcessor::addZoned` (hardware mode only) | INFERRED | the suite's zoned add test adds fields with A-F digit nibbles and checks the result and that decimal overflow stays off; the excess-6 adder fits all four digits of its case, face-value weighting (the native model) does not. |
| In the hardware mode, AZ/SZ with unlike signs add operand 1 to the inverted operand 2 digits (nines' complement + 6) with a first carry of 1 in the same adder; without a carry out of the top digit the result is complemented back the same way and takes the other sign | `MainStorageProcessor::addZoned` (hardware mode only) | INFERRED | the suite's zoned subtract test (A-F nibbles, a negative result) fits it in every digit; for decimal digits it is ordinary subtraction, and the suite's decimal cases still pass |
| A CSP write to an MSP register 60-7F from a CSP register byte with bad parity leaves that MSP register byte with bad parity until it is written again; an MSP instruction that indexes through XR1 or XR2 with a bad byte is suppressed with an MSP check: SB5 82, SB2 02 (SB2 80 off), IAR on the instruction, level 5 | `CspCore::executeOp4`, `MspBridge::markMspRegisterBadParity`, `MspHardware::markBadParity`, `MainStorageProcessor::indexesThroughBadRegister` | INFERRED (effect, SB5 82 as a whole) / ASSUMED (IAR, which uses beyond indexing check) | the suite's register parity test senses a byte in even parity, writes it into XR1's high byte, starts a branch through XR1 and expects SB2 02 without 80, SB4 00, SB5 82, and SB4/SB5 clear after the SB6 check reset. What 80 and 02 of SB5 mean separately is not known |
| In the hardware mode, ST of a register one of whose bytes has bad parity is suppressed with an MSP check: SB5 42, SB2 02 (SB2 80 off) | `MainStorageProcessor::storesBadRegister` | INFERRED (XR1, SB5 42 as a whole) / ASSUMED (the other registers) | the suite's second register parity test stores XR1 with a bad byte and expects SB5 42; SB5 80 then reads as "used for an address" and 40 as "used as data", with 02 common to both: our reading, not documented |
| A CSP register-space access whose address byte has bad parity also records the check in the MSP, beside the CSP's PEB 01: SB5 01 on a read (RMPR), SB4 80 on a write (WMPR) | `CspCore::executeOp4`, `MspBridge::mspAddressParityCheck` | INFERRED | the suite's third register parity test makes such an access in its level 5 handler after an MSP data parity check and expects SB5 43 = 42 + 01; the MSP control check test writes register 60 through a bad-parity address and expects SB4 80, SB5 00. Earlier tests that rely on PEB 01 alone still pass |
| With storage configuration register 36 bit 80 on, a CSP main storage access is not valid: SB4 10 (SB2 02), no access, the CSP's machine check | `MspBridge::resolveMain` | ASSUMED | the suite's T2093 sets 36 bit 80 over the sized configuration, makes one CSP store, expects a machine check with SB2 02 and SB4 10, and puts 36 back. What bit 80 does to MSP accesses, and whether the address matters, is not known |
| A CSP store (STM, STMH) of a register byte with bad parity reaches main storage and is an MSP check at once: PEB 01 (beside the CSP's data flow bit), SB4 08 (documented as the single-bit error bit), and registers 35/34 hold the real 2K frame of the byte | `CspCore::storedBadParity`, `MspBridge::mainStorageDataParityCheck`, `MspHardware::storageDataParityCheck` | INFERRED | the suite's storage card test (T2094) stores a bad-parity halfword into each card and expects, in its machine check handler and before any read, PEB 01, SB4 exactly 08, SB5 00 and 35/34 equal to the ATR it used. In ECC mode the bad parity also goes into the check bits (next row) |
| Main storage has ECC on each halfword: a single-error-correcting, double-error-detecting code with six check bits, each data bit's column having three syndrome bits on. Ordinary stores generate the check bits, so nothing is modelled for them. A CSP store with SB6 10 (ECC mode) instead writes check bit 0 from the high byte's parity and check bit 1 from the low byte's, both as the bytes arrived (bad parity inverts them), and the other four as zero. A CSP read of such a halfword decodes the syndrome: one bit named is corrected (a check bit's error leaves the data alone) and, with SB6 08 or 04 on, SB4 gets 0C and it is an MSP check (PEB 01); any other syndrome is uncorrectable, SB4 04, data as stored. 35/34 hold the frame. The kept state ends when the halfword's data change | `MspBridge::eccStore`, `MspBridge::eccRead`, `MspHardware::storageEccCheck` | INFERRED | IBM's MS ECC test T2061 (DSKT01) checks the correction of every one of the 22 bits and the uncorrectable cases; the columns and the ECC-mode check-bit source are derived from it (private research note). SB4 0C on a correction and the SB6 08/04 reporting enable are what the test reads; the bit names for 04 and the enable bits are open. MSP-side reads are not checked; the native model never enters ECC mode |
| CMR bank code 2 (CMR 04) translates the CSP's accesses through the ATRs at 80 (task group 1); code 3 is then A0 | `kCmrGroupBase` (MspBridge.cpp) | INFERRED (code 2) / ASSUMED (code 3) | replaces the earlier ASSUMED order (2 = A0, 3 = 80) of M-02: T2094 sets CMR 04 and the ATR at 80 for its CSP stores and checks the frame the store used |
| LMH with R1 = R2 leaves the loaded halfword in the register; the step of R2 by 2 is lost | `CspCore` (LoadMainHalfword) | INFERRED | the suite's MSP program test (T2051) loads the halfword at MS 0008 with LMH r1,(r1)+2 and compares it with the MSP's IAR; the research recorded the same rule from the A2003 programs |
| LMH and STMH use the aligned halfword holding the address in R2 (bytes *a* and *a* + 1 for an even *a*, *a* - 1 and *a* for an odd one), without a prefix as with one. Without a prefix the step adds 2 to R2 as it was, so an odd address stays odd; under a prefix it still leaves the halfword's address + 2 | `CspCore` (LoadMainHalfword, StoreMainHalfword), `alignedHalfword` | HIGH for LMH, INFERRED for STMH, ASSUMED for the step | the 5362's BASIC assist loads the task's 32 saved ATRs with LMH from an odd address (60AA-60B1, the address of the last byte less 6) and writes them to the MSP; read as *a*, *a* + 1 the last entry takes a byte from beyond the table, names a frame beyond storage and stops the machine with SRC 0090 at `RUN`, seen with a one-line program. No unprefixed STMH with an odd address has been seen; the bus is the same. The assist's loop reads the same halfwords whether an odd R2 becomes *a* + 2 or *a* + 1 |
| The levels' priority: machine check, then interrupt levels 1, 2, 3, 4 and 5, then the main level. A level is interrupted only by one of higher priority, so a supervisor call (level 5) waits for a timer or device handler that is running, and such a handler interrupts level 5 | `CspCore::sampleInterrupts` | VERIFIED for the System/34's control processor, this CSP's ancestor (SY31-0458, chapter 4, lists the order); INFERRED for the 5362 | replaces the reverse order, 5 first. The nucleus's level 5 dispatcher turns interrupts off while it changes the current task's pointer, which the 8-ms timer's level 2 handler reads in two steps with no protection: this only works if level 2 interrupts level 5 and not the other way round. The microcode of Releases 1, 3, 4, 5 and 5.1, over three models, has both. With 5 first, a supervisor call between the two reads made the handler count the task's time in another 64K block; r3-csp's COBOL compiler stopped with SRC 0083 after that changed a resident instruction |
| LM (byte) with R1 = R2 and C = 1 steps R2 first, then writes the byte: the byte keeps its half, the other half holds the stepped address | `CspCore` (LoadMain) | HIGH (the byte survives) / ASSUMED (the other half, by analogy with RMPRB) | the 5362 microcode's SVC entry copies an SVC's three inline bytes with three post-stepped byte loads, the last one into the high byte of its own address register. With the step written last, SVC 10's entry point number read back as the high byte of the stepped address, the entry-point table was indexed past its end and the Reload's first program resumed in zeros (SRC 0015); with the byte written last the Reload reaches SSP sign-on. ISA vectors ST-16c/d |
| LCS/LCSH (control storage loads) with R1 = R2 and C = 1: still load, then step (the step wins) | `CspCore` (LoadControl, LoadControlByte) | OPEN | no use seen; the LM evidence does not cover them, and the RMPRB/RMPR2 split shows forms can differ |
| RMPR2 with R1 = R2 (no prefix) leaves the pair read in the register; the R2 decrement is lost. RMPRB with R1 = R2 keeps its rule: the byte read stays and R2 steps down after the load | `CspCore::executeOp4` | INFERRED | DSKT01's supervisor takes a request's address from XR1 with `RMPR2 r1,(r1)-1` on an SVC and reads the request from exactly that address: the MSP program builds the request at its XR1, and one byte lower the diskette IOB fails the start address check. The research spec's R-13 (03-msp-bridge.md) says the value read stays for both forms (agrees) but also that the decrement applies after the load, which for the 2-byte form takes the value read down by one (conflicts); its evidence is the byte form only |
| A CSP register-space write whose address had bad parity in its low byte sets SB4 83, not 80 (80 stays for a bad high byte) | `MspHardware::cspAddressParityCheck` | INFERRED | the suite's test T2097 gives the low address byte bad parity and expects SB4 exactly 83 and SB5 00; T2090 does the same to the high byte and expects 80. What 02 and 01 mean here is open |
| Writing SB6 with 01 on forces a storage parity check: SB4 40 and an MSP check (PEB 01) | `MspHardware::writeRegister` (SB6) | INFERRED | the suite's test T2091 writes 01 to SB6 and expects the machine check with SB4 exactly 40 and SB5 00, both cleared by a check reset |
| The SB1 01 forced check also sets SB4 20 | `MspHardware::writeRegister` (SB1) | INFERRED | the suite's test T2092 writes SB1 01 and expects the machine check with SB4 exactly 20 and SB5 00 (the documented name of SB4 20, first 2K page accessed, does not explain it) |
| Once register 36 (storage configuration) is non-zero, a CSP write of an ATR naming a 2K frame beyond installed storage (or wider than the ATR holds), or of a PACT naming a real 64K block beyond it, is a storage exception: SB4 01 and an MSP check; the register keeps its value. FFFF, the all-held-bits value and PACT 80 are not addresses | `MspHardware::atrBeyondStorage`, `pactBeyondStorage` | INFERRED (ATRs, the IAR's PACT) / ASSUMED (other PACTs, the kept value, the register-36 condition) | the suite's test T2095 sets register 36, then writes walking high bits to an ATR and 40/20 to the IAR's PACT, expecting SB4 01 for each, and FFFF without a check. Earlier tests write wide ATR values and beyond-storage PACTs without a check before register 36 is set |
| A soft stop sets SB2 40 (kept until a reset, like the other SB2 bits) | `MspHardware::recordStop` | INFERRED | the suite's fast load test (T2054) soft-stops an MSP program with SB1 4E and expects SB2 40 on and 80 off. That 40 belongs to the soft stop and not to the fast save that runs with it is ASSUMED. The nucleus's level 5 handler tests 80, 22 and 02 only, so C-06 is unaffected |

### 18.5 Fixed disk: the 21ED adapter and its drive

The 5362's fixed disk is device 1 of the data storage attachment at B0
(`Disk21edAdapter` and `FixedDiskDrive` in
`src/Processors/Microcode/Attachments/FixedDisk21ed.*`). The adapter is
built with the attachment at each power-on. It reads its sectors through
the machine's disk image when there is one; without one it is a blank
drive. Its writes reach the image as section 18.6 says. The drive here is the
30 MB one (the 60 MB one is in section 18.6): 446 cylinders the arm reaches (0-442
data, 443 the drive-type cylinder, 444 the customer engineer's cylinder,
445 the last), 4 heads, 68 sectors of 256 bytes in 70 slots a turn. The
type cylinder reads EBCDIC "30" and then blanks. `trace disk` shows the
adapter's commands, drive operations and transfers; `show csp` shows its
registers and the drive's arm.

Every rule below came from DSKT01 5.10's fixed-disk maps: the adapter tests
and the drive tests that the CSU maps MA2FF, MA215, MA216 and MA217 run.
The rules were found by reading what each test checks and then running the
test against the model. With them, every test in MA215, MA216 and MA217
passes. The run reaches the second TA2FF, which looks in the configuration
list for a drive record at address A0, unit 2. SIM/36's list, like a real
base 5362's as far as we know, has the drive at B0, unit 1, so the map
stops with SRC 194F at about 469 million instructions. That record is disk B
of a 60 MB or larger machine, which section 18.6 adds.

**The adapter (registers 20-3B).**

| Rule | Grade | Evidence |
|---|---|---|
| An IOL 7 with bit 01 resets adapter and drive: 20 02, 21 02, 22 06, 23 80, the diagnostic registers cleared (DK-E2) | INFERRED | the ROS's and the adapter tests' reset checks |
| 20: 10 command rejected, 08 bad parity at the drive, 02 the drive's start latch off. A write of 20 clears 10 and 08 and drops the request | INFERRED | the adapter tests read 20 after each command; the parity test needs 08 |
| 21 is the command, written last. Every command but 03 ends with the device's request (IOCS 8 40) | INFERRED (DK-E5) | the ROS and every adapter test wait for it; 03 is the ROS's "no request" case |
| A rejected command: 26 02 when it names read and write at once (10 and 20), otherwise 27 80 | INFERRED | one adapter test sends FF and wants 27 80 and 26 00; another sends 32 and wants 26 02 and none of 27's error bits |
| 22 and 25 keep bit 80 but read back seven bits | INFERRED | the ROS's register wrap reads them as seven bits (DK-E3); the drive tests use both bits 80 (below) |
| Reading 21-27 loads the bus latch 28. A drive status operation loads it too, and while it is read again it follows the drive's lines. A wrap byte stays latched | INFERRED | the drive tests sample 28 thousands of times after one status operation and count the line changes |
| Command 02 is a drive operation named by 22: 00-03 read status register 0-3, 04-07 write 23 to command register 0-3 | INFERRED (DK-E5) | the drive tests |
| With 22 bit 08 the bus's parity bit is forced on. A byte with an odd number of ones then reaches the drive with bad parity: the drive ignores it, 20 08 and 27 40. A byte with an even number goes through. A status read with the bit does nothing | INFERRED (bytes) / ASSUMED (status reads) | one adapter test sends 00 and then 01 that way and wants 20 to read 02 and then 0A; the wrap test sends 00 that way to each drive register and must see no error |
| 31 <- 02 wraps 33: 3B ~33, 3A 74 with the odd parity of 33 in bit 01 (inverted when 32 is 06); no request (DK-E4) | INFERRED | the ROS's wrap |
| 31 <- 01 sends 32 out on the tag lines: 3B ~32, 3A 14 with 32's odd parity. Its request comes up at the next write of 28 (corrected in section 18.6; it was "at once") | INFERRED | the parity adapter test sends 04 and wants 3B FB, 3A 14 or 15, and after it writes 28 waits for the request |
| Command 01 with 22 bit 80 seeks to the head and cylinder in 22 and 23; without the bit it does nothing | INFERRED (the seek) / ASSUMED (no bit) | an adapter test seeks with 01 and then reads IDs of that cylinder; after a reset 22 and 23 hold 06 and 80, which would be a cylinder the arm cannot reach |
| Commands 10 (read) and 20 (write) move sectors by cycle steal: as many as 24 counts (negative as for a verify, 00 one), or fewer if the attachment's length holds fewer, and only those bytes. With 22 bit 80 the arm seeks first. Without it the arm must already be on the cylinder. Off it, or beyond cylinder 445, the command is rejected with 26 40. The arm stays on the last sector | INFERRED | an adapter test reads cylinder 444 without the bit while the arm is on 443 and wants 26 40; others write without the bit after a verify with it and want success |
| A 10 or 20 moves no more sectors than 24 counts, however long the attachment's transfer | INFERRED | SSP's install clears its library space one sector at a time, 24 = 00, with IOL 0 FF. With the transfer's whole length per command, each write ran far past its sector, later sectors took data from too far on, and the arm ended on another cylinder, so the next write without 22 bit 80 was refused. With the count each command writes its one sector and the refusals stop. A scan's 24 = 00 counts 256 (below); that a read or write takes it for one is what this install showed, and where the two differ is open. Still open: a transfer that runs past the end of a cylinder, which SSP retries a sector later |
| After a 10 or 20 the registers name the last sector moved: 22 and 23 its head and cylinder (22 keeping bit 80), 25 its sector, and 24 has counted up by one less than the sectors moved (00 stays 00 for one sector; E0 becomes FF after 32) | INFERRED | SSP's disk code works out how many sectors a command moved from 24 read back against 24 written, plus one, and the next sector from 25 read back plus one, stepping heads at 68 and cylinders at four heads. With the registers left as written each 32-sector write started one sector after the last and overwrote it; counting up by the sectors moved left a one-sector gap; one less makes the writes follow on. A scan's 24 follows the same rule (below) |
| Command 11 verifies: sectors read without moving data, 24 counting them as a negative number (FF one, FE two). The arm stays on the last one | INFERRED | an adapter test verifies the last sector of a cylinder with FE and then wants the next cylinder's IDs under head 0 |
| Command 12 reads at the arm's cylinder and head; 22 and 23 are not an address | ASSUMED | an adapter test sends 12 with 22 01-03 and 23 00 after a seek and takes the first read that works |
| Command 13 moves the IDs that pass under the drive's selected head, from the next one on, for the attachment's length. Each is 4 bytes: 00, sector, head << 2 with the cylinder's high bits, the cylinder's low byte | INFERRED | a drive test reads two IDs a sector and checks the second's head and cylinder for every head; an adapter test reads ten IDs after a seek. The flag byte's value is ASSUMED |
| Command 13 for 256 bytes or more moves the IDs and ends with 20 bit 10 and 26 bit 08 | ASSUMED (the length it starts at, and what bit 08 means) | one adapter test of Release 2.00's microcode reads 256 bytes of IDs and wants this end; 8 and 40 bytes must end clean, also across the end of a track. The same test in 3.00 and 5.10 passes over the result. Release 2 runs it at every IPL from a 60 MB disk and stops with C927 and SYS-0019 otherwise; on a 30 MB disk it does not run it |
| Command 14 repeats the last command's outcome: after a data check the same reject, otherwise nothing | INFERRED | one adapter test wants 14 to end cleanly after good verifies and with 26 80 after a data check |
| A write with 25 bit 80 leaves sectors whose check field does not match their data. A read with the bit gets them; a read or verify without it is rejected with 26 80 (data check). A plain write makes the sector good again | ASSUMED (the meaning) / INFERRED (the outcomes) | the same adapter test writes three sectors that way, reads one back with the bit, verifies it without and wants the data check, then writes it plainly and verifies it cleanly |
| Bad parity on a register read of device 1 does not occur: the DPC check stays for device numbers with nothing behind them (18.1) | INFERRED | the supervisor reads 20 right after the reset and halted on the check when device 1 was empty |
| Storage-to-buffer moves (IOL 8 40 with IOCL C 04) fill the selected buffer one after another: each starts where the last ended, and IOL 8 60 sets the position back to the buffer's start. The buffer keeps its bytes across IOL 8 60 | INFERRED (one program) | the load module directory search (Reload, function 2) resets the buffer once, then makes eight 1024-byte moves while its storage address walks through its argument area, and its scan then needs the argument's first 256 bytes at buffer offsets 0-FF. The setup's scan segment makes one move after a reset, which this leaves as it was. A buffer-to-storage move still starts at the buffer's start (ASSUMED) |
| Under IOL 9 0E a storage-to-buffer move carries one block (the first IOL 1 + 1 bytes, then 128), not the whole transfer. A 21ED write started in step (IOL 8 20) after such moves, under IOL 9 bit 40, takes its bytes from the buffer, the moved bytes over and over, with no cycle steal and the address left as it was; IOL 8 60 between the moves and the write keeps the bytes. The diskette card asks for them a sector at a time, and each sector goes on where the one before stopped, until the next IOL 8 (INIT writes its label track this way). The moved bytes stay for the next writes in step, each from their first byte, until new moves or another device transfer through the buffer (ASSUMED). The moved count is in the checkpoint (version 54) | `DataStorageAttachment::bufferTransfer`, `fromStorage` | INFERRED (the rule, from the microcode's own fill routine) / INFERRED (IOL 9 bit 40: in a traced Reload every write in step had IOL 9 44 and followed such moves, every other write IOL 8 00 and IOL 9 04) / ASSUMED (mode 0E, the narrowest that separates the runs seen) | the generation fills the VTOC's unused slots and the history file with one 256-byte pattern: eight one-block moves with the address set back every second, then one in-step write of 20 sectors (IOL 0 27, and F3 for the history file). Copying the whole transfer from storage put control-storage data in 18 VTOC sectors, and SSP's IPL procedure stopped on them (SYS-1966); with the rule the VTOC and the history file match a natively installed 5.1 disk. The Reload clears its library space the same way, with IOL 0 FF: the moves once, then about 55000 single-sector writes in step whose address is never set back. An earlier version left out IOL 0 FF and dropped the moved bytes after one write, so that space got control-storage data, and CNFIGSSP read them as stations in the configuration member; applied to any IOL 9 with bit 08, it broke the IPL's two 0C moves of a whole 1024 bytes (SRC CFD2) |
| A scan started with IOL 8 20 (the byte serializer) walks the buffer in step with the data: buffer byte k against data byte k. Delimiter bytes (IOL A) compare nothing; each run of other bytes is one argument, judged in turn, and the first whose compare satisfies IOL 9's condition is the hit. IOS 8 shows that argument's compare and the hit; IOS A is the buffer offset of the delimiter after it. With no hit IOS 8 shows the last argument's compare without the hit, and IOS A the data's length (ASSUMED) | INFERRED (one program) | the directory search fills the buffer with one 8-byte pattern per directory entry (the 2-byte module ID, six FF delimiters), scans with IOL 9 30 and IOL 8 20, posts completion 44 on IOS 8 equal and hit, and takes IOS A - 1, halved, as the word offset of the hit entry, whose next words it reads as the module's sector and length from the sector the scan left in storage. Without it the search found no module and the Reload halted with SRC 0001 at 479 million instructions |
| A device's scan that hits passes its data through the buffer: afterwards the buffer holds the data from its system origin, and a buffer -> storage move (IOL 8 40) gives them, not the arguments. A scan fed by the wrap keeps its arguments (18.11 W-7) | INFERRED (one program) | right after the directory search's hit the Reload moves the buffer to control storage where the scan's storage address was left, and soon after tests a word in that area (two bits of it send the Reload down its dump path, SRC 0041 and the System Termination Utility). With the arguments (the module ID and FF delimiters) left in the buffer the word read FFFF and the Reload took the dump path; with the sector's data it goes on (SRC 2031-2036). The setup's diskette scan and the wrap tests are unchanged |
| A device's scan in step with the serializer (IOL 8 20) stores nothing in main storage: its data go only through the buffer, the storage address stays where it was and no block is counted. The CSP's buffer -> storage move after a hit puts the hit sector at the request's buffer. This reverses, for in-step scans only, the earlier assumption that a scan's data always go to storage; a scan started with IOL 8 00 (the setup's scan segment) still stores them, and with the reversal applied to it too the setup's checkout halted with SRC CFD2 | INFERRED (one program; the reversal) / ASSUMED (IOL 8 00 still storing, kept because the setup passes with it) | SSP's library directory search starts each sector's scan without loading the storage address again. With each scanned sector stored and the address running on, some 34 KB of directory data overwrote the request's own block in main storage, the completion matched no request and the MSP was never resumed. With scans kept out of storage the hit sector lands at the request's buffer, SSP reads the phase 1 program from the library and writes it to the IPL region, as the native install does |
| Any other device to storage transfer in step with the serializer (IOL 8 20) stores nothing either: the storage address stays. Its blocks are counted. Whether the buffer keeps the data afterwards is not modelled | INFERRED (one program) / ASSUMED (the count) | SSP's INIT reads every track back this way after it formats it, with the storage address still at the end of the ID table it formatted from. Stored, the fill bytes ran over the table (128 bytes a sector, 6656 on cylinder 0 head 1), the next track was formatted with B8 B6 B7 B9 for IDs, and INIT called three cylinders defective and gave up (SYS-1684, SYS-1671). It builds each track's IDs by adding to the last track's, so the table has to survive the read |
| A device's scan that ends without a hit leaves the arguments in the buffer, so the next sector's scan, started without loading them again, meets them | INFERRED (two programs) | SSP's search of the library directory loads its arguments once and scans one sector at a time. With the data left in the buffer after a miss, the second sector was compared with the first sector's data, a false hit at its first argument, and SSP took the program it looked for as missing. With the arguments kept the search walks on to the entry, 133 sectors in, as the native install's single scan finds it |
| Command 10 while the attachment scans reads sector after sector from the address, at most as many as 24 counts (a negative number as for a verify, 00 is 256), and stops at the first that satisfies the scan. That sector, or the last one when none does, is the one passed to the attachment and judged. 22, 23 and 25 then name it (head, cylinder, sector); 24 is the next row's. Sectors run on across heads and cylinders in linear order (ASSUMED) | INFERRED (one program) | the directory search sets 24 to F6 (ten sectors, the directory's allocation) with one read and the attachment's length one sector, then reads 22-25 back; the module it wants is in the directory's third sector. A read without a scan still moves the attachment's length whatever 24 holds |
| After a scan by command 10, 24 has counted up by one less than the sectors read, hit or miss, as after a read or write. So a hit in the range's last sector and a miss over the range both leave FF, and IOS 8 tells them apart; over 256 sectors (24 = 00) a hit in the first leaves 00, one in the fifth 04 | INFERRED (three programs) | The microcode works out 24 as the complement of the sectors wanted less one, at most FF, so 00 asks for 256; afterwards it takes the sectors done as how far 24 moved plus one, and the hit sector it gives SSP follows from that. SSP's BLDLIBR scans the VTOC's 21 sectors for a free slot, which was in the last of them: with the hit sector counted too, SSP got a sector past the range, wrote no VTOC entry and reported nothing. SSP's program that merges a feature's modules into the system library's directory scans it for the place of the first new name. An earlier version of this model took 00 for one sector and let a miss move it to 01, so the microcode's loop counted two sectors for each one read: the search still found the right sector, but SSP was given a place twice as far into the directory, put the names there, and the feature's install then ended with SYS-0334 because the directory was out of order |

**The attachment's byte counters.** IOS 1 and IOS 2 read IOL 1 and IOL 2
counted down by the bytes a device moves, staying at 7F once they run out.
Bit 80 as loaded is kept. INFERRED: several adapter tests and a drive test
want 7F in both after a transfer (with IOS 0 FF). The rule lives in the
attachment, so it applies to the diskette too, whose programs we know do
not read IOS 1 or 2 after a transfer. The native As36 CSP has no
attachment, and `csp-attachments none` builds none, so neither changes.

**The drive.** Time is guest time; the turn starts at time 0.

| Rule | Grade | Evidence |
|---|---|---|
| 3600 rpm, 70 sector slots a turn, 68 sectors used | ASSUMED (speed) / HIGH (format, the 5247 manual) | the drive tests count slots per index and sector marks per turn |
| Status 0: 10 ready (motor up to speed and no seek), 20 on cylinder, 40 index (slot 0), 08 on except during the sector mark (the first 9 % of each slot), 80 fault latch, 04 seek error | INFERRED (lines) / ASSUMED (the 9 %) | the drive tests count the 08 line off between 7 and 11 % of 8192 samples over a turn, and need 60 in step with the turn |
| Status 1 C9. With control selection 2: 49, 80 the sector mark, 10 a bit clock. Selection 3: C0 and a 5-bit counter | INFERRED (the tests' masks) / ASSUMED (rates) | the drive tests' AND/OR summaries of status 1 under each selection |
| Status 2: 20 the 30 MB drive, 02 always on, 10 index, 08 the sector mark (not while seeking), 04 the arm on cylinder 0, 40 seek complete, 80 on track (also while a seek settles). A wrap byte (command register 3) shows once instead | INFERRED | the drive tests' recalibration, track 0 and settle checks; the ROS takes 20 off as the 60 MB drive (DK-E7) |
| Status 3: the sector count's two low bits, Gray-coded 0, 2, 3, 1. With selection 2, a byte counter in 3C that steps several times a slot; otherwise 30 | INFERRED | a drive test watches 254 Gray steps in order with none missed, and the counter changing at least five times between them |
| Command register 0 holds head and cylinder high bits and selects the head at once. Writing register 1 seeks. 40 recalibrates and clears the seek error | INFERRED | the ID test selects heads with register 0 alone; the seek-error test recalibrates head by head |
| A seek takes 150 us + 80 us x the square root of the distance, then settles for 80 us. A recalibration adds 1 ms. Ready, seek complete and the sector mark are off meanwhile; on track comes back for the settle | ASSUMED (values) / INFERRED (limits) | the seek timing test samples the lines during seeks of 20 to 444 cylinders and wants motion and settle counts inside its table's limits |
| A seek beyond cylinder 445 leaves the arm and sets the seek error (status 0 04) | INFERRED | the seek-error test seeks to 445, then 450, and wants the error only for the second |
| Control (command register 2): 80 clears the fault latch, sets the start latch off and recalibrates. 40 sets the fault latch. 20 starts the motor (not ready for 100 ms, start latch on). 10 sets the start latch off. 03 is the diagnostic selection | INFERRED (bits) / ASSUMED (100 ms) | the ready-drop and start-latch checks of the drive tests |

**Unit tests:** `tests/FixedDisk21edTests.cpp` drives each rule through the
attachment's registers. Its last test runs a few words of CSP code of our
own on a configured 5362 to read 20 at B0 device 1.

### 18.6 The 60 MB 5362: two drives at data storage attachment 2

A 5362 with 60 MB drives has two data storage attachments. Attachment 1 at
B0 keeps the diskette (device 6) and, when there is one, the 6157 tape
adapter (device 2, section 18.7). Attachment 2 at A0 has disk A as
device 1 and disk B as device 2. It is a plain attachment: there is no bus
coupler at A0 on any base 5362. A 30 MB 5362 has disk A at B0 device 1 and
nothing at A0; the card in the slot that a data storage controller would
take is a pass-through card. Both attachments are the same classes:
`DataStorageAttachment` at either address, and `Disk21edAdapter` with a
`FixedDiskCapacity` (`FixedDiskCapacity::kThirtyMegabytes` or
`kSixtyMegabytes`).

**How you choose it.** The fixed disks follow the size of disk0's volume,
by the rule the native CSP already uses for its unit definition table
(docs/machine-models.md, "Volumes and the unit definition table"):

| disk0's volume | the microcode CSP's 5362 | the native CSP's table |
|---|---|---|
| exactly 60 MB (`create disk0 <file> 60M`) | one 60 MB drive, disk A at A0 device 1 | the 60 MB records, the drive on adapter 2 |
| exactly 120 MB | two 60 MB drives at A0: disk A on the volume's first 60 MB, disk B on the second | the Advanced/36 records |
| anything else, or no disk | the 30 MB drive at B0 device 1 | 30 MB records for exactly 30 MB, else Advanced/36 |

So there is no new setting. We looked at the alternatives: two new
`csp-attachments` values, or a separate disk-configuration key. They would
add a second way of saying what the volume's size already says to the native
CSP, and the two could disagree. So the disks add no `csp-attachments` value.
`default` means "the cards of the machine you described", and disk0 is part
of that description. The As36 path does not change: it has no channel, and
its table follows the same sizes as before. The one difference is 120 MB.
There the native table keeps the Advanced/36 records, because the native CSP
has one disk. The microcode CSP has the real two-drive machine.

**What a 30 MB machine has at A0.** Nothing. The ROS and DSKT01's
configuration step probe A0 and take the channel error (CEB 40) as "no
attachment 2", and both go on. SIM/36 leaves A0 empty on a 30 MB machine.
The maintenance manuals' overview diagrams show the pass-through card in the
path on every base machine and a data storage controller in its place only
with external 9332 disks (track T2's configuration note, findings A-2 and
A-4: VERIFIED from the diagram, INFERRED that the pass-through card answers
no address of its own).

**Writes that last.** A fixed disk keeps what it is written across an IPL,
which builds the cards again:

- A sector below the drive-type cylinder goes to the volume as its attach
  mode allows. `attach disk0 <file>` writes the file. `overlay` keeps the
  write in the volume's own in-memory overlay. These are the native disk's
  modes, through `storage::DiskBackend::writeSector`.
- What the volume refuses (a `readonly` attach, a sector past its end), the
  type and customer engineer's cylinders (443/444 or 886/887), and the
  sectors written with a bad check field go to a `FixedDiskStore`. The
  machine (`MicrocodeControlProcessor`) owns one per drive.

So these writes survive an IPL but not quitting, like the overlay. A
read-only file is never changed. Configure-Customize's writes (the
microcode area, the directory and the libraries, all below the type
cylinder) go to the file; the unit test writes a sector, closes the
volume and reads it back through a new one.

Follow-up: the customer engineer's and drive-type cylinders are not kept
across quitting. A real drive keeps them. Nothing seen so far reads them
across a power-off: the ROS writes the CE sector again at each IPL, and
the type record is generated from the drive's capacity.

**What DSKT01 5.10 does on it** (diskette IPL, 2026-12-26):

| Machine | Where it stops |
|---|---|
| 30 MB (default) | SRC 194F, processor wait, 469,252,875 instructions since the absent-device sense rule (section 18.7; 469,252,877 before). MA2FF finds no disk B |
| one 60 MB drive | SRC 194F at 558,608,859, after MA215-217 on disk A at A0 (558,608,830 with a tape drive as well) |
| two 60 MB drives | MA215-217 on disk A, TA2FF finds disk B (A2 record A0 unit 02), MA215-217 on disk B. Then SRC 195F, processor wait, at 772,751,314. Each drive has 5 sectors written |

**Option 1000 on the larger machines** (2026-12-27, track T4). The setup
runs to End Checkout on one 60 MB drive, on one 60 MB drive with a 6157,
and on two drives (a 120 MB disk0). The answers are the same as on 30 MB
(section 19.2). The 60 MB machines write 3104 sectors to disk A. The
two-drive machine reports 120 MB of internal disk, but it also writes only
disk A, 3028 sectors; disk B keeps its 5 test sectors. The features screen
says the 6157 is supported only when the tape is attached. On the tape
machine the checkout menu has three options: the work station, the tape
(section 18.7) and the end. No new rule was needed until the disk IPL
(18.8, W-8 in 18.11).

At that stop, the configuration list the supervisor built (MS 0D00) has:

- the system, CSP storage and MSP storage;
- the work station controller and system console at C0;
- attachment 1 at B0 and attachment 2 at A0;
- 21ED records for A0 units 01 and 02;
- the diskette at B0 device 6.

MA2FF's step after disk B is another operator map, as track A reads it. Its
SRC is 195F, not the 194F the 30 MB machine shows. The work station
controller is never loaded, and the console stays blank.

A diskette IPL never takes the ROS's disk path. A disk IPL of the 60 MB
machine does, with the banked counters (18.1):

1. status 2 reads C6, with the 30 MB line off;
2. the ROS reads cylinder 886 and gets "60";
3. it writes the customer engineer's cylinder 887 and reads it back;
4. it loads 64 sectors from cylinder 0 and leaves with SRC 2296, as DK-E8
   has it.

**Choices.** The grades are as in section 2.

| Choice | Grade | Why |
|---|---|---|
| 60 MB and larger: the diskette at B0, disk A and disk B as devices 1 and 2 of the attachment at A0. 30 MB: disk A at B0 device 1 | HIGH (the 5362 maintenance manuals' card tables, read by the research) | DSKT01's MA2FF tests disk A and then looks for disk B at A0 unit 02 (track A). The native CSP's 60 MB records put the drive on adapter 2 |
| A device's request shows in IOCS 8 as bit 80 >> device: disk A 40, disk B 20 (DK-17). SILSB at A0 is 02 | VERIFIED (the bits) / HIGH (SILSB) | the attachment already worked so. DSKT01's adapter tests on disk B wait on bit 20 |
| The 60 MB drive: twice the tracks per surface. Data cylinders 0-885, the drive-type cylinder 886 (EBCDIC "60"), the customer engineer's 887. Status 2 bit 20 off | HIGH (886/887, bit 20: the ROS's code, DK-E7) / ASSUMED (the text after "60") | the ROS's disk IPL takes the 60 MB path. Per track A, the ROS chooses by the status bit and the cylinder; the string is a constant in its code |
| The 60 MB arm reaches cylinders 0-891, twice the 30 MB drive's 446. A seek's time goes by the distance on the 30 MB drive's track pitch, so 2d cylinders take as long as d | ASSUMED | DSKT01's seek and seek-error tests pass on both 60 MB drives with it. The test "21ED drive, 60 MB: the arm reaches cylinder 891 ..." |
| Disk B reads the second 60 MB of a 120 MB volume | own design | one disk0 holds both drives, so no second disk device is needed |
| The configuration follows disk0's size (table above) | own design | the native CSP's rule. No new setting |
| The tag lines (31 01) raise the device's request at the next write of 28, not at once. 31 03 (with the wrap) is the same | INFERRED (two tests on disk B) / ASSUMED (what the 28 write stands for) | TA207 sends the tag, waits for the request and fails if one comes, then writes 28 and waits for one. TA203 sends the tag again and again with no request allowed in between. The waiting routine compares its select with 20, so for disk A (select 3x) it watches bit 20, and the test passed with any rule. For disk B it watches bit 20, which is disk B's own. Correction to section 18.5's "at once" |
| A 30 MB machine has nothing at A0 | VERIFIED (the manuals' card table and diagrams) / INFERRED (that the pass-through card answers nothing) | the probes take the channel error and go on |
| A0 is a plain data storage attachment: no bus coupler, IOS E reads 00 | VERIFIED (configuration) / INFERRED (the IOS E value) | track T2: the setup's tape probe takes A0 for a data storage controller when IOS E reads 20 after IOCL E 20, so a real attachment 2 cannot read 20 there; the controller belongs to the 9332 machine only |
| A drive's writes go to disk0 as its attach mode allows. The rest goes to a store the machine owns, which lasts until quitting | own design (the native disk's modes) | a fixed disk keeps its data across an IPL. Before, a second IPL repeated the first run exactly |

**Unit tests.** `tests/FixedDisk21edTests.cpp` covers:

- the 60 MB drive's status line, its type cylinder, its reach and its seek
  time;
- the two-drive card at A0, with each drive's own request bit, and disk B on
  the volume's second half;
- the tag lines' request at the next write of 28;
- writes in each attach mode across a rebuild, and the type cylinder kept out
  of the image;
- a bad check field across a rebuild.

Two tests run a few CSP words of our own on a configured machine. One shows
which cards and devices answer for 60 MB, 120 MB and 30 MB volumes. The other
shows writes surviving a power-on, with a read-only file left unchanged.

### 18.7 The 6157 streaming tape: device 2 of the data storage attachment

The 6157 is a QIC-24 cartridge drive behind a QIC-02 interface. On the 5362
its adapter is device 2 of the data storage attachment at B0, with registers
40-4C in the card's window. Two new classes in
`src/Processors/Microcode/Attachments/` model it:

| Class | What it is |
|---|---|
| `Tape6157` | the adapter: the register window, the latches that turn the drive's line edges into requests, the 512-byte block buffer and the strobes that move a block |
| `Qic02Drive` | the drive behind the QIC-02 lines: the command handshake, the status bytes, motion and the cartridge. The cartridge is the machine's tape drive (`devices::TapeDrive`), so it is the same `attach tape0` image every other SIM/36 tape path uses |

**Configuration.** The adapter is present only when the machine has a tape
drive (`attach tape0`) on a microcode 5362 with `csp-attachments default`
**and a disk of 60 MB or more** (a 60 MB or 120 MB disk0, section 18.6).
The 6157 is a feature only of the 60 MB and larger 5362: its card table
gives the tape adapter's slot as "feature; if 60 Mb or more of disk storage"
(VERIFIED, track T2's note, A-2). Such a machine has attachment 2 at A0, and
the setup's tape segment WB200 starts with an I/O to A0 that only that
machine answers; a 30 MB machine with a tape was never sold. So on a 30 MB
machine with `attach tape0` SIM/36 leaves the adapter out and prints once:
`note: this 30 MB 5362 has no tape adapter; the 6157 needs a 60 MB disk0
(create disk0 <file> 60M)`. Without a tape drive,
device 2 is not there: 48 reads 00 with a DPC parity check, as before.
There is no bus coupler at A0 (section 18.6), and the tape's UDT record
names no controller in front of it (byte 1 FF). The cartridge can come and go. Checkpoints carry the adapter, the
drive and its pending timed events. The cartridge position is the machine's
own (its tape position is saved with the media).

| Rule | Grade | Evidence |
|---|---|---|
| 48 always reads the attachment ID 1F. Writes to it do not come back | INFERRED | the setup's disk probe writes FF and 00 to device 2's register 8 and must not read them back; the tape probe, run after it, must still read 1F |
| 44: 10 Ready, 04 Exception, 08 taken latch, 02 ready end. Write 20 clears the ready-end request, 10 clears the taken/exception latches, 02/04 set them; a write with 08 enters wrap mode | INFERRED | the tape transients' use of the register; research TP rules |
| 45: 10 Reset, 08 Request, 04 Online. Reads back 1E of what was written plus the recycle latch; whole in wrap mode | INFERRED | as above |
| 46 data, 47 causes, 4A end of transfer and wrap sequencer, 4B reads 8F of what was written with 10 set when 80 is not, 4C clears latches, 41/42 write/read block strobes, 43 recycle | INFERRED | as above |
| A block moves on IOL 8 00 with IOCL E 20 only while device 2 is selected; the adapter answers 47 02; one 512-byte block per strobe | INFERRED | without the select check the diskette's own IOL 8 00 starts a tape transfer and its ROS path halts |
| QIC-02 handshake, the six status bytes, the command set (select, rewind, erase, retension, write, file mark, read, space, read file mark, status, self tests) and the end-of-data status 86 A0 | VERIFIED (interface) / INFERRED (which commands the 5362 code uses) | QIC-02 interface; the transients' command bytes |
| Timings: handshake 20 µs, motion 2 ms, block 500 µs, reset 500 µs | ASSUMED | only order matters to the code seen so far |
| A sense (IOS, IOCS) to an address no attachment answers reads 00 and loads it, with CEB 40 as before. It no longer leaves the register unchanged | ASSUMED (the value) / INFERRED (that it is not the old register) | the setup's probes load the expected answer into the target register before the sense (A0 coupler probe: 20 then IOS E). Keeping the register made an absent A0 look like a bus coupler, so the tape probe asked the absent A0 and never saw 1F. The ROS detects absence through CEB 40, not the value, so nothing seen tells 00 from FF |

**How the setup finds the tape** (DSKT01 5.10, option 1000). Autoconfig
runs a series of probe segments; each appends its UDT records to the
system UDT. The tape segment asks A0 whether it is a bus coupler (IOS E
must read 20), then reads device 2's register 8 through A0 or directly at
B0. On 1F it appends a tape record (type B2, adapter B0, device 2) to the
system UDT. The setup's installed-features screen shows "6157 supported"
from that record; correcting the screen by hand is refused as a hardware
mismatch, so the drive has to be detected. A separate segment flags a
missing prerequisite for tape: the work station controller record and the
main storage size.

**Effect on the gates.** The ROS gate still agrees on 2,450,031. Option
0000 now ends at SRC 194F after 469,252,875 instructions (was 877). The
tape probe segment runs in option 0000 too. It now reads 00 from the absent
A0, skips the coupler setup (10 instructions fewer) and asks B0 directly,
where the missing device 2's parity check takes 8 more. The 60 MB counts in
18.6 were not measured again.

**Where the walk stands** (2026-12-27). On a 60 MB machine with a tape,
option 1000 builds the unit definition table track T2 recorded (65 B0, 67
A0, A2 FF A0 01, D2 B0 06, B2 FF B0 02 "6157 TAPE"). Since the wrap rules of
section 18.11 its device walk passes every record: CF61, CFC2, CF65, CF67
(attachment 2, its wraps), CFA2, CFD2 and CFB2. The tape record's test
segment runs WB200's register and wrap tests on device 2 (wrap mode, no
cartridge motion) and passes at about 488.6 million instructions, and the
Configure-Customize menu is on the console by about 540 million. The halt at
00C1 that the 30 MB machine with a tape gave (WB200's I/O to an absent A0)
cannot happen any more: that machine has no tape adapter now. Option 0000
on 60 MB with a tape ends at SRC 194F after 558,608,830 instructions. The
tape is not moved in the walk. The test that moves the cartridge is the
checkout's, behind the menus, below.

**Tests** (`tests/Tape6157Tests.cpp`, our own few-word programs on a
bench data storage attachment): the attachment ID and reset; Reset and
power-on status; the read-backs of 45, 47 and 4B; the handshake latches and
interrupts; illegal before status; the self tests; an empty drive; blocks
written and read back with a file mark and end of data; write protect;
erase; wrap mode and the sequencer; the recycle latch; a checkpoint taken
while a rewind runs; and, on a configured machine, 48 reading 1F with a tape
and 00 without. `tests/CspControlTests.cpp` checks that a sense to an absent
address reads 00.

**The checkout's tape test** (DSKT01 5.10, option 1000, 2026-12-27, track
T4). On the 60 MB machine with a tape the checkout menu after
Configure-Customize offers the 6157. The route, from that menu:

| The checkout | You do | What runs |
|---|---|---|
| shows its menu | `2` and Enter | the checkout asks for the wrap connector |
| wants the wrap connector | `set tape0 wrap on`, Enter | a transient tests the adapter's lines and data bus through the plug: data out comes back as data in, and Reset, Online, Request and 45 bit 02 come back on 44 |
| wants the drive back on its cable with a scratch cartridge | `set tape0 wrap off`, `attach tape0 <file> new`, Enter | reset, status and self test 1 (C2), then reset, status, select, retension (24) and self test 2 (CA), which erases the cartridge |
| wants the cartridge write-protected | `eject tape0`, `attach tape0 <file> ro`, Enter | the drive's own self test (CB), which needs a protected cartridge |
| reports success | Attn | back to the menu; `3` and Enter ends the checkout |

Each step answers as the real checkout does when the operator gets it
wrong. If the cartridge is not write-protected, the error is CSU-5BFD. With
no cartridge it is CSU-5B81. With the drive left on the cable during the
plug test it is CSU-5BFE. The research harness's CSU runs give the same
codes, FD and 81, for the first two (TP-34).

| # | Rule | Grade | Evidence |
|---|---|---|---|
| T-1 | The wrap connector at the adapter's cable connector loops the host's lines back. Request comes back as Ready (44 10), Reset as Exception (44 04), Online as 44 bit 20, and 45 bit 02 as 44 bits 02 and 01. 44 then shows the looped lines and no latches. The drive sees nothing of it | INFERRED (masks) / ASSUMED (which line feeds which bit) | the plug test writes 45 14 and wants 44 24 under the mask F5, then 45 0A and wants 10 and 02 set and 11 under the mask, then 45 00 and wants 00. The pairing of 14 to 24 and of 0A to 13 is not unique; the one chosen follows the QIC-02 line names |
| T-2 | Through the plug the 49 strobe brings data out back as data in, unchanged. A byte with an odd number of ones arrives with bad parity (47 bit 10). The plug does not loop the parity line, and the adapter sees it held up | INFERRED | the plug test sends AA, 55 and 00 and wants each back with 4B at 02 and at 01. It wants no parity error for FF and wants one for 01 and for 10 |
| T-3 | Exception rising while the host holds Reset is the drive answering the reset: 44 shows it on the line but does not latch it. A rise at any other time latches 04 as before | INFERRED | the drive tests reset a drive whose status was already read, never write 44 10, and after the six status bytes want 44 without 04 (CSU-5BF4 otherwise). The first reset after power-on found Exception already up, so it latched nothing either way |
| T-4 | The wrap connector is an operator action, `set tape0 wrap on\|off`, and belongs to the machine's tape drive (`devices::TapeDrive`), like its cartridge | own design | the checkout tells the operator to plug it in and out. Nothing in the adapter can do it |

`show csp`'s drive line now counts what the drive did to the cartridge:
`n motions`, which is rewinds, retensions, erases, spaces and self test 2,
and `n blocks moved`. The tape checkout above leaves 2 motions and no
blocks: the retension and the erase. A checkpoint carries the plug, the
counts and the cartridge's position. Before version 51 a snapshot dropped
a one-file cartridge and kept no position on the microcode CSP. Now the
image travels in its own section (section 10), and the 6157's part of the
record winds the restored cartridge to where it was.

Tests (`tests/Tape6157Tests.cpp`): the plug's lines, data and parity, with
the drive untouched; Exception under Reset not latched; a checkpoint with
the plug and a position, and one refused without a cartridge.
`tests/MachineStateTests.cpp`: a native checkpoint with a one-file
`.tap` and `.aws` cartridge, restored with its framing and its position.

### 18.8 Disk IPL

**What the ROS does.** With `set machine ipl-source disk` the 5362 ROS
checks the 21ED and its drive, writes the customer engineer's sector,
reads the first 64 sectors of the disk into control storage 0000-1FFF
and enters the code in the 63rd sector (control storage 1F00) with SRC
2296. What it runs from there is whatever the disk holds.

**Where a bootable disk comes from.**

- A volume that SIM/36's native CSP built holds nothing at the 63rd
  sector: the native CSP never needs the CSP's own disk bootstrap. The
  ROS enters zeros there and the CSP loops at 1000 with SRC 2296 held.
  Such a volume is not a disk the hardware CSP can start from.
- The 5362's Configure-Customize (DSKT01 with option 1000, then its
  second and third diskettes) writes the CSP's disk area itself: the
  bootstrap, the directory and the microcode library, about 3,000
  sectors on a 30 MB drive. On SIM/36 it runs to its completion panel
  at about 1,335 million CSP instructions, and the disk it leaves starts
  through the ROS. The run is deterministic: two runs leave the same
  disk.
- Installing SSP on that disk is panel function 2 (Reload): the CSP's
  microcode comes from the disk, the MSP's system from the diskette.
  A diagnostic diskette IPL (function 3) cannot start an SSP diskette:
  the ROS reads the IPL program from cylinder 1 in 512-byte sectors,
  the microcode diskettes' format, and an SSP volume 1 has 1024-byte
  sectors, so the read fails with SRC 210F.

**Where it stops.** The customized disk's IPL passes the storage test
(SRC DFFF, about 24-330 million instructions), the CSP/I tests and the
work station adapter's error-checks test, which starts command chains
that are meant to fail and expects the adapter's length and time-out
checks (§18.3). Function 1 then stops at about 479 million instructions
with SRC 0015, the MSP finding no valid operation: the disk holds the
CSP microcode but no SSP yet. Installing SSP through function 2 is the
next step.

**The 60 MB and two-drive disks** (track T4, 2026-12-27). Each disk that
Configure-Customize wrote IPLs to the same stop: SRC 0015 with the Program
Check light, 296 sectors written. The stops come at 494,707,360
instructions on one 60 MB drive, 501,369,553 with a 6157 (its device walk
also passes CFB2), and 513,177,544 on two drives. The 30 MB disk stops at
479,063,365. The device walk from the disk is the diskette's: CF61, CFC2,
CF65, CF67 (attachment 2), CFA2, CFD2. It needed one rule, W-8 in 18.11.
Before it, the 60 MB machine's CF65 test of the attachment at B0 read
IOCS B and found the buffer bit 01 off: on that machine nothing had
selected a buffer at B0 since power-on, because its disk is at A0. The
walk logged the attachment (entry `65 B0`) and the IPL loaded the work
station controller's code instead of starting the MSP. The console then
showed a reference code and a system message, and the IPL went no
further.

**Reload (function 2).** Past the adapter test the Reload loads its modules from the
disk's control storage library through disk scans (section 18.5), then
reaches SRC 2050 and SRC 1111 at about 479.08 million instructions.
The CSP then reads the SSP volume's IPL program into main storage and
starts the MSP on it. That program looks for a system in the disk's IPL
region, finds none, copies itself there with a disk write and transfers
to itself through SVC 10; the SVC's entry point number reaches the
microcode through a post-stepped byte load into its own address register
(section 18.4). From there the Reload reaches the SSP sign-on panel for
generation and reload, about 45 million instructions later, with the
same diagnostic the native CSP shows on an empty system area (see
[Installing SSP 5.1](installing-ssp-5.1.md)); the native CSP and the
microcode CSP see the same SVC sequence from that program.

From the sign-on panel the install runs to the end of generation, and an
IPL from disk (function 1) then reaches SSP's IPL sign-on panel: section 21
has the route, the command file and the gate.

| Rule | Where | Grade | Evidence |
|---|---|---|---|
| The IPL status byte (processor sense 7) carries the run function's IPL type: 00 for function 1, 10 for function 2 (Reload), 20 for function 3. `set machine ipl-source` only sets the run function the machine is built with (diskette function 3, disk function 1); from then on the function the panel holds at a Load decides, on the modelled panel and on the card alike, so `set panel function 2` and `press panel load` on a machine built from the diskette is a Reload. The panel's function is read again at each power-on reset | `MicrocodeControlProcessor::iplStatusFor`, `configurePanel`, `powerOnReset` | VERIFIED (the bytes: the control panel card's own firmware, run on SIM/36's 8051 core, answers sense 7 with 00/10/20 for functions 1/2/3) / INFERRED (what the microcode does with 10) | track P2's measurement. What a disk IPL with 10 does next is open |
| Configure-Customize writes the CSP's disk area through the disk volume, so a read-write `disk0` keeps it after quitting | `FixedDiskDrive::writeSector` | VERIFIED (SIM/36 runs) | the finished disk read back from its file IPLs in a new process; the unit test writes, closes and reads back |
| A SIM/36 native volume has no CSP bootstrap at the 63rd sector | `test/microcode-load.py` volumes | VERIFIED (SIM/36 runs) | the ROS enters 1F00 and loops at 1000 |

### 18.9 The operator panel as the built-in debugger

The 5362 operates from a front panel on the control-panel interface card
(slot F). A customer engineer selects a numbered **function**, and the panel
displays and changes the machine's state: this is the hardware's built-in
debugger. SIM/36 models the panel as the microcode CSP's debugger and operates
it with one verb.

**Where the functions live.** The control-panel interface card carries its own
microcontroller with its own firmware; that firmware runs the panel functions
by driving the stopped CSP over the service interface (stop, sense and load
registers, step). With the card's program file SIM/36 runs that firmware
itself (§18.10); without it SIM/36 uses the model below. The CSP IPL ROS sits on the same card but holds none of
them — a static read of the ROS finds only the IPL-status and load-option
senses on one straight-line path, no function dispatch and no display/alter or
step routine, and the ROS is overlaid once IPL finishes. On the 5364 the PC
replaces this panel processor and drives the same interface. So the panel
functions are a separate processor's code, outside the CSP: modelling them in
SIM/36's panel model is the correct layering, not a stopgap. The one exception
is function 7 (below), which is CSP microcode loaded from disk.

**The panel commands.** `show panel` shows the panel; `set panel function <1-E>` selects
the function; `set panel key normal|service|manual` turns the security key;
`set panel data <hex>` keys digits into the entry/display; `clear panel` clears
the entry; `press panel load|start|stop|enter` presses a key. It is a
device-operation command, beside the console and station ones, not beside the
monitor's own `show`/`dump`/`poke`/`break`/`step`: those are SIM/36's view of
the machine, while the panel commands operate the guest's panel the way an operator
does. So it adds no second debugging command family (the user's standing
rule), and the §18.9 tests prove its results equal the monitor's own on the
same state. On the native CSP it refuses, as the `cs` forms do.

**The 5362 functions** (SY31‑9016, in our own words):

| Fn | What it is | What the panel commands do |
|---|---|---|
| `1`–`4` | IPL, Reload, IPL diagnostic diskette, Dump | `press load` in 1-3 resets the machine in place (the same reset as `ipl`) and IPLs with that function: sense 7 is 00, 10 or 20; `3` needs the key in Service |
| `5`,`6`,`8` | System Reset, Power Off, Lamp Test | reported |
| `7` | Console Alter/Display | a CSP microcode utility loaded from disk (main storage, control storage, disk, I/O storage, MSP registers from the console): the panel only starts it; SIM/36 does not emulate it. The monitor's `dump`, `poke`, `show disk0 sector` and `write disk0 sector` are that capability (§20), and function 7 runs unmodified once an SSP system runs on the CSP |
| `9` | Start CSP | resumes; `start` runs it |
| `A` | Communications line status | reserved here |
| `B` | Display CSP status | shows the running level and MAR |
| `C` (`e`) | Display/Alter LSR | `enter` an LSR number 00–3F, `press enter` to show it; `enter` a value and `press enter` to alter it |
| `D` | Display/Alter control storage | `enter` an address, `press enter` to show the word; `enter` a value and `press enter` to alter it and step on |
| `E` | Address Compare and Stop | `enter` a control-storage address, `press enter` to set a stop there |

`press panel select` and `press panel input` follow the switch as the panel's
program does: at Normal they reach only function 1 and key no digits, and the
turn to Normal clears the digits.

In functions `B`–`E` the Start key steps the CSP one instruction ("Start
Function steps CSP"); the CSP is restored on Start CSP (`9`). The service
functions (`7`, `B`–`E`) need the security key in Service or Manual.

**How the modelled functions are checked.** The panel-processor functions act
on the stopped CSP's own state, which the monitor already reaches: the panel
reads and writes through the very accessors `show csp`/`set csp lsr`/`dump cs`/
`poke cs`/`break cs`/`step` use, so the two agree by construction. The
`panel:` cases in `tests/MicrocodeDebugTests.cpp` assert the equality for every
function.

**Grades.**

| Rule | Grade | Why |
|---|---|---|
| The panel functions run on the control-panel card's own microcontroller, driving the stopped CSP, not in the CSP IPL ROS | VERIFIED | the card carries a microcontroller + its own EPROM beside the CSP ROS (card photo); the ROS has no function dispatch or service routine (static read); the 5364 PC replaces this processor and drives the same interface |
| The 5362 function list (1–E) and what each does | VERIFIED | SY31‑9016 (5362 Maintenance Information Manual), restated in our own words |
| Functions `B`–`E` stop the CSP and display/alter an LSR, a control-storage word or a breakpoint, and Start steps the CSP | VERIFIED (what they do) / INFERRED (that modelling them as service-processor ops on the stopped CSP is faithful) | the manual's text for each function; the service-interface mechanism is the same one the 5364 PC uses |
| Function 7 (Console Alter/Display) is CSP microcode loaded from disk, covering main storage, control storage, disk, I/O storage and MSP registers | HIGH | the manual describes it stopping the MSP and using the system console, distinct from the panel functions; the panel only starts it |
| Each modelled function reads/writes exactly the state `show csp`/`set csp`/`dump cs`/`poke cs`/`break cs`/`step` address | VERIFIED (by construction + tests) | the panel calls the same accessors; the `panel:` tests assert equality |
| The security key gates the service functions (Service or Manual) and function 3 (Service) | INFERRED | the manual states the gate for the diagnostic IPL; extending it to the other service functions is operational judgement |
| The hex-entry/display protocol: one datum at a time, latched on the first Enter, altered on the next, Start steps | observed in the panel firmware (the modelled form differs in keys, not in results) | the real panel (§18.10) keys four digits with four Input keys, runs the function with Start Function and flips address/value with Display. D: Start shows the word, Start again writes the keyed value (when changed) and moves to the next word. C: Start shows the LSR, Start again steps the CSP one instruction and shows it again. The modelled `press enter` gives the same values; `tests/PanelCardTests.cpp` checks C and D on one state |
| The security key gates the panel's keys | observed in the panel firmware | at Normal only Select Function and Start Function work, and Select Function keeps function 1 (so Reload and the diagnostic IPL are selected at Service), the panel IPLs by itself at power-on with function 1, and the Input digits (the IPL option) are cleared; at Service every key works and power-on does not IPL. So an IPL with an option, such as option 1000 of the self-test diskette, is done at Service |
| Function 2 (Reload) and 3 reach the ROS as the IPL status sense | observed in the panel firmware | sense 7 answers 00, 10 or 20 for functions 1, 2 and 3 (bits 6-7 are two card inputs, 0 here); senses 5 and 9 answer the low and high byte of the keyed digits |
| Processor load F,C (hardware IPL request) | observed in the panel firmware (differs from the model) | the panel program acknowledges it and restarts the CSP; the modelled panel stops for it. The modelled form is kept as is for now, as the gates' paths never reach it |
| Address compare | observed in the panel firmware | function E: key the address, Display, set the rightmost digit to 1, Start Function; when the CSP reaches the address the card stops it, turns the compare off, selects function E and shows status 2 |
| The `C`/`e` naming and that function `C` is the LSR display/alter | HIGH | from the manual's function index |
| Load in a run function resets the machine in place and IPLs with that function, using the same reset as `ipl` | own design (the panel's Load) | one reset path; the selected function reaches the ROS as sense 7 |
| Digits keyed on the modelled panel before Load are the IPL option for that Load | own design (the panel's Input keys) | the ROS reads the option from the panel's digits; at Normal the card's program clears them and the option reads 0000 |

**The password-recovery scenario (acceptance, not target).** The realistic use
of the built-in debugger is the lost sign-on recovery a customer engineer did —
with function 7, Console Alter/Display, which needs SSP running on the CSP, not
yet there on the microcode CSP. The same goal with SIM/36's own monitor tools,
on a running SSP system, is §20.

### 18.10 The control-panel card running its own program

The 5362's control-panel card (slot F) is a small computer: an Intel 8031
with 128 bytes of RAM, an 8 KiB program EPROM (2462239) and, in the same
program space just after it, the CSP's IPL ROS (8264791). The two EPROM
images close with the same checksum rule, which is how they were matched.
When the user has the program file (docs/firmware.md, item `5362-panel`)
SIM/36 runs it unmodified on its own 8051 core, and the panel is the real
one. Without it the panel is modelled (§18.9). SIM/36 holds no byte of either
file; the tests that need them skip without them.

**The 8051 core** (`Mcs51Core`) is clean-room work from the public MCS-51
instruction set and peripheral descriptions:
- every opcode, with its cycle count;
- port reads of the pins, but of the latch for read-modify-write;
- timers 0 and 1 in modes 0-3;
- the serial port in modes 0-3, with the baud rate from timer 1;
- external interrupts;
- two interrupt priorities.

`tests/Mcs51Tests.cpp` has its own vectors: hand-assembled programs for the
flags, DA, MUL/DIV, banks, bit space, MOVX/MOVC, ports, a timer interrupt and
a serial frame.

**The card around it** (`PanelCard`), all observed in the panel firmware:
- **Display and keys.** Port 1 selects one of five display digits (four data
  digits and the function digit) and one of seven key lines. A segment latch
  drives the digit, active low. One input bit reads the selected key.
- **Inputs.** Port 3 reads the CSP stopped line and the security switch.
- **Service interface.** A set of external registers:
  - two data bytes with their odd-parity bits;
  - a command register and a strobe;
  - a status byte with the CSP's level code and a check bit;
  - the lights;
  - a parity-latch reset;
  - the system reset and power-off pulses.
- **Commands.** Through the interface the program can:
  - stop, start, reset or step the CSP, or quiesce it;
  - read the processor and channel error bytes and the condition register;
  - load the data, mode and address registers;
  - run a mode word, a small operation on the CSP: read or write a local
    storage register or a control-storage word, set the run control and the
    compare address, or read the interrupt level backup or an MSP register.

  The command set is the same as the one the 5364's PC uses on that machine
  (the research's PC-side notes).
- **The serial port** is a remote panel for the service position. It works
  only at Service and is not connected here.

**What it does.** Observed in the panel firmware unless the line says otherwise:
- **Power-on.** The program checks its RAM, timer and EPROM checksums, then
  tests the service interface on the CSP. It resets the CSP, writes and reads
  back registers and control storage, and checks the parity, wrap and
  condition-register paths. A failure shows a code E0xx on the display.
- **IPL (functions 1, 2, 3 with Start Function).** The program:
  1. stops the CSP;
  2. saves the CSP's state to control storage if the CSP stopped on a check;
  3. resets the CSP and runs the interface test again;
  4. writes the whole ROS from its own program space into control storage,
     a word at a time;
  5. resets the CSP and starts it.

  SIM/36 drives this the way an operator does. It sets the switch to Service,
  selects the function (3 for the diagnostic diskette, 2 if the panel was
  left at Reload, else 1), keys the option and presses Start Function. Then it
  turns the switch to Normal, unless an option was keyed: Normal clears the
  option.
- **Serving the CSP.** When the CSP stops on a panel request (processor sense
  5, 7 or 9, processor load E,x or F,x), the program reads the stopped
  instruction from the interrupt level backup, answers into the CSP's
  register, and either starts the CSP again or leaves it stopped:

  | Request | Card's answer |
  |---|---|
  | E,0 | Program light; SRC shown; CSP left stopped |
  | E,3 | Processor light; SRC shown; CSP left stopped |
  | E,9 / E,A | CSP restarted |
  | E,C / E,D | Console light on / off; CSP restarted |
  | F,C | acknowledged; CSP restarted |
  | F,E | SRC shown; CSP left stopped |
  | F,F | power off |

  SIM/36 routes these requests from `PanelServiceProcessor` to the card. If
  the card leaves the CSP stopped, that becomes the same stop the modelled
  panel would give.
- **While the CSP runs, an IPL included,** the display does not follow the
  reference code. The program's main loop waits for the CSP to stop, for a
  check and for a key. Its timer interrupt scans the keys, the switch and the
  digits, and shows the communications line status in function A. Neither
  reads a register of the running CSP. The panel requests of an IPL (the
  senses, E,A) carry no code to show. So during an IPL the display is:
  - at Normal: blank, function digit included;
  - at Service: the function and the option keyed.

  A code shows when the CSP stops with it (E,0, E,3 or F,E), with the Output
  Display light. `trace src` and `show csp` show the codes of a running CSP,
  and so do the digits of the Windows GUI, by its own choice
  ([gui.md](gui.md), "Operator Panel").
- **Functions B-E** act on the stopped CSP as §18.9's grades describe.
  Function 9 starts the CSP. Function 8 lights every lamp and segment.
  Function F (beyond the list) shows a level number.

**Determinism.** The card runs in the CSP's thread:
- at power-on, for a key press, and for each panel request;
- in 8051 cycles, at 12 MHz;
- until its program has gone quiet.

It runs only at those points, so a run with the card is as repeatable as one
without. No reference code is missed in between: the program shows none
while the CSP runs. The gates say which they use: `SIM36_FIRMWARE_5362_PANEL` names the
program, or the scripts set `set firmware 5362-panel none`.

With the card, `csp_ros_5362` still matches the reference trace line for line:
2,450,031 instructions, the same stop. There is one difference. The CSP starts
with the registers that the card's self test left, while the reference started
from zeros. In the trace this shows only as the SRC field of the first two
lines, before the ROS sets LSR 0B. The script leaves that field out until the
ROS first changes it, and compares everything else.

**Snapshots** hold the card (section 10.1, since version 48). This includes
its processor, so a restore goes on exactly where the save was. The program and
the ROS come from this session's files. Restoring a card record without the
program is refused, with the command that configures it.

**The panel commands** stay the same and work the card's keys and switch:

| Words | What they do on the card |
|---|---|
| `function X` | presses Select Function until X shows |
| `enter <hex>` | presses each Input key until its digit shows |
| `clear` | keys 0000 |
| `key` | turns the two-position switch (Manual is Service) |
| `press load`, `start`, `enter` | Start Function |
| `press display` | the Display key |
| `press select` | Select Function, once |
| `press input <1-4>` | an Input key, once; 1 is the leftmost |
| `press stop` | explains that the 5362 panel has no Stop key |

The answer is the panel as it then shows: digits, function, lights and
switch.

**Load in a run function**, with or without the card, does what the panel's
Load does: `set panel function 2` then `press panel load` resets the whole machine
in place and IPLs with function 2. The reset covers the CSP, the MSP and the
attachments; the media stay attached. With the card its program then does
the IPL. Without it the modelled panel answers sense 7 with 10 for
function 2. With the card, function 2 and 3 are selected at Service (`set panel
key service` first), as on the real panel. Without it only function 3 asks
for Service; `press panel select` also reaches function 2 only there. `ipl` stays the monitor's own reset.

**The IPL option at Load.** The ROS and the microcode read the IPL option
from the panel's digits (senses 9 and 5). `set machine ipl-option` gives the
digits a machine starts with, and is fixed once the machine has IPLed.
Digits keyed with `set panel data` after `set panel function`
(which clears them) become the option for that Load, and the answer to
`press panel load` names it. With no digits keyed the machine's option
stays. So a machine set up with option 1000 (the customer setup) does a
normal disk IPL with `set panel function 1`, `set panel data 0000`, `press panel
load`. If it is left at 1000, the disk IPL's microcode refuses the option
and stops with its own error SRC once it has loaded. With the card, its
program gets the same digits when it powers on again at Load.

| Rule | Grade | Why |
|---|---|---|
| The panel card's processor is an 8031 running 2462239, with the ROS in the same program space | VERIFIED | the program's reset and interrupt vectors, its use of the 8051's peripherals, and its ROS load from that space all run correctly on the core; the checksum rule is the same for both images |
| The card's I/O, keys, display and service-interface commands as modelled | observed in the panel firmware | the unmodified program passes its own power-on tests on them and drives every function in the tests |
| The CSP state after the card's IPL equals the modelled power-on for the ROS's path | observed in the panel firmware | with nothing attached the ROS stops at the same address with the same SRC either way (`tests/PanelCardTests.cpp`) |
| The display does not show the reference codes an IPL passes through | VERIFIED (option 1000) / observed in the panel firmware (the rest) | SA21-9487-3 step 8.9: 1000 stays on the panel during the checkout, or until a reference code takes its place. SC21-9026-1: the display is blank in normal operation; it does not name the IPL. The program, run without a pause through three IPLs (the setup diskette with options 0000 and 1000, and the disk) of some 900 code changes each, read no register of the running CSP and changed no digit until the CSP stopped with a code. Only this one version of the program is known |
| The two card inputs in the IPL status sense (bits 6-7) read 0 | ASSUMED | their source on the card is not known |

### 18.11 The data storage attachment's wraps (the 60 MB setup)

**What stopped.** On every 60 MB machine the customer setup (DSKT01 5.10,
option 1000) halted at CS 6457 with SRC CF67 at about 426.0 million
instructions: the device walk's third phase for attachment 2 (the `67 A0`
record) found a fault. Track T2 traced it to a wrap test that loads one of
the card's buffers from control storage and compares the other with it, and
found the second buffer still empty. The attachment at B0 never runs those
tests: its record's segment (`65 B0`) only moves a buffer to storage and
back (IOL 8 40), which already worked, so the 30 MB setup passed.

Attachment 2's segments, in the order they run, each phase comparing what
arrived with what was sent:

1. **Buffer to buffer.** Buffer 1 is loaded from storage (IOL 8 40,
   IOL 0 06, IOL 1 63: 868 bytes). Buffer 1 gives to device 1 (IOCL 4 20,
   IOL 9 06), buffer 2 takes from device 2 (IOCL 4 40, IOL 9 00); both
   serializers are started (IOL 8 20). There are 868 strobes of IOCL F 60,
   and then buffer 2 is moved to storage and compared.
2. **Storage to storage.** The same, with IOL 8 00 on both buffers, the
   address LSRs set per buffer (IOCL E 30 and 20) and the transfers in
   control storage and then main storage. The count is 1928 or 2048 bytes;
   there is no buffer move.
3. **Buffer moves** under IOL 9 0C/08 and IOL B 02/01/00, as at B0.
4. **The scan through the wrap.** Buffer 1 holds three search arguments
   between delimiters FD and scans (IOL 9 30, 10, 22) 1280 bytes that
   buffer 2 gives from 1792 bytes of storage. The expected IOS A and IOS 8
   are given for each case, and the data must arrive in storage.

| # | Rule | Where | Grade | Evidence |
|---|---|---|---|---|
| W-1 | A transfer is IOL 0 whole 128-byte blocks after a first block of (IOL 1 & 7F) + 1 bytes on the system side, (IOL 2 & 7F) + 1 on the device side. It used to be read as (IOL 0 + 1) x (IOL 1 + 1); the two agree whenever IOL 1 is 7F, as in every program run before | `transferLength`, `deviceLength` | INFERRED (one program) / VERIFIED (IBM's name for IOL 1: "the number of bytes in the first block") | segment 1 loads 868 bytes with IOL 0 06, IOL 1 63 and compares 434 words (100 + 6 x 128 = 868), with 868 strobes |
| W-2 | A buffer's first block ends at its first 128-byte boundary: the system side starts at offset 127 - (IOL 1 & 7F), the device side at 127 - (IOL 2 & 7F). So the two start IOL 1 - IOL 2 bytes apart | `systemOrigin`, `deviceOrigin` | INFERRED | this explains the offset of 3 that the diskette test TD232 showed (the research's diskette rules): it loads 12 bytes (IOL 1 0B) and strobes 9 (IOL 2 08), and they are bytes 3-11. The fixed origin of 3 is gone. In segment 1, buffer 2's IOL 1 is not loaded before it takes its bytes, so the device side cannot depend on the system side's count |
| W-3 | IOL 9 (the buffer mode), IOCL 4 (the buffer's device) and the serializer are one set per buffer, like IOL 0-2 (DK-E6) | `Counters` | INFERRED | segment 1 sets IOL 9 06 / IOCL 4 20 under buffer 1 and IOL 9 00 / IOCL 4 40 under buffer 2 before strobing both |
| W-4 | IOCL F ("set diagnostic storage device reads and writes") strobes the device bus once for the devices it names, one bit per device (80 >> device), as in IOCL D. A buffer whose serializer runs and whose device is named gives its next byte if its IOL 9 has 04, and otherwise takes the byte | `diagnosticStrobe` | VERIFIED (the name, SY31-9035's table) / INFERRED (the rest) | segments 1, 2 and 4: 60 names devices 1 and 2 under either bit reading. In phase 3 the receiving buffer has IOL 9 02 and IOCL C 02, the sender 06 and 06 |
| W-5 | IOL 8 00 starts a whole transfer through the serializer. On the first strobe the giving buffer is loaded from storage; after the last strobe the taking buffer is stored. Each uses the IOCL C and IOCL E in force when its IOL 8 00 was given. Device end and channel end follow | `startSerializer`, `strobeBuffer` | INFERRED / ASSUMED (all at once rather than block by block) | segment 2. The real card steals as it goes; segment 4 polls the sender's IOS 0 for the prefetch and goes on without it when the poll times out, so the count is not modelled. A device's own strobe (the diskette's) never moves a whole transfer |
| W-6 | A taking buffer with fewer bytes left than the giver lets bytes pass until the counts meet: the two transfers end together, and the shorter takes the last bytes | `diagnosticStrobe` | INFERRED (one program) | segment 4 gives 1792 bytes to a scan that takes 1280 and compares storage with the source from its 513th byte |
| W-7 | A scan fed by the wrap takes the data aside, so the arguments in its buffer stay. All arguments, in turn, are compared with the data's first bytes, and the first that meets the condition is the hit; IOS A is the delimiter after it | `finishScan` | INFERRED | segment 4: equal at the second argument (IOS A CE) when the data are 55, and the first argument's low or high hit (IOS A 7E) for data of 44 and 77. Its data are uniform over their first 256 bytes, so this does not say which data bytes an argument meets (see 18.5 for the in-step scan) |
| W-8 | IOCS B bits 03 read the buffer in use: 01 for buffer 1, 02 for buffer 2. A card that no IOCL B has selected on since power-on (or one given 00) uses buffer 1 and reads 01. Before, the bits read back the last IOCL B, 00 at power-on | `ioControlSense` | INFERRED (one test) | the disk IPL's CF65 test of the attachment at B0 wants IOCS B bit 01 on, then 04 with IOCL C 04 and off with IOCL C 00. On the 30 MB machine the disk driver had loaded IOCL B 01 at B0 before, so the test passed with either reading; on the 60 MB machine nothing had, and the test failed (18.8). Every IOCL B seen loads 01 or 02 |

**Result.** With W-1 to W-7 the 60 MB setup's device walk passes every record (CF67 at
426.25 million). It goes on through CFA2 and CFD2 and shows the
Configure-Customize menu, as the 30 MB setup does. With a tape attached the
walk also passes CFB2 (section 18.7) and the menu follows by about 540 million.
The 30 MB setup, the ROS gate (2,450,031 instructions), option 0000 (SRC 194F
at 469,252,875) and `selftest_5362_setup` are unchanged.

**Tests** (`tests/DataStorageAttachmentTests.cpp`, our own data on the
bench attachment):

- the first-block length;
- the per-buffer mode and device;
- buffer-to-buffer strobes of 868 bytes, with a strobe of another device
  moving nothing;
- the IOL 1 - IOL 2 offset;
- a whole storage-to-storage transfer with a shorter taker;
- a three-argument scan through the wrap in four cases;
- IOCS B's buffer bits before and after IOCL B (W-8).

`selftest_5362` now has a 60 MB run with a tape as well (section 19.3).

### 18.12 The communications line card: SLCA-E at 40

The 5362's own communications line is a line card on the CSP's channel at
address 40, on interrupt level 2. IBM's SDLC modules `$SECP` (primary) and
`$SECS` (secondary) drive it directly; there is no controller in between.
`set machine csp-attachments slca-e` fits it. Without that a machine has no
card, as before.

| Class | What it is |
|---|---|
| `LineCard` (`src/Processors/Microcode/Attachments/`) | the card: registers, two timers, the interrupt request, transmitter, receiver, cycle steal and wrap mode. It works a bit at a time |
| `SdlcLine` (`src/Devices/`) | the cable: a modem on a nonswitched line, and the station at its far end |
| `SdlcFraming` (`src/Devices/`) | flags, zero insertion, NRZI and the frame check |
| `SdlcStation` (`src/Devices/`) | the SDLC station a `CommLinkBackend` speaks through, in the role opposite the guest's. The native CSP's MLCA uses it too |
| `SdlcLineStation` (`src/Devices/`) | that station on an `SdlcLine`: turns, polls, time-outs and repeats, in guest time |

**The link.** When line 1 is configured for snusnu, the card's line gets a
station with that link behind it ([snusnu-link.md](snusnu-link.md)). Other
lines have no card. Without a configured link nothing is at the far end and
the guest hears silence. The link is connected when the guest raises data
terminal ready and disconnected when it drops it. `show comm` shows the
card's line and its link, and `trace comm` the frames.

- *Role.* The station finds the guest's role anew at each opening of the
  line. A guest that sends SNRM, XID or TEST unasked is the primary. One that
  has loaded its station address and sent nothing for a second is the
  secondary once a call comes in; the call waits until then. No setting names
  the role.
- *Speed.* The machine is held to real time from the opening of the line
  until it closes, except while the link to the concentrator is down or
  refused. That includes the first connection attempt and an open line with
  no call. Without a configured link, or without a network, it runs at its
  own speed. This holds for `start` and `step` alike.
- *Checkpoints.* A checkpoint keeps the line open but not the call. After
  loading one the link is connected again, and nothing answers the guest's
  polls until it calls anew. Nothing is made up for the guest: it sees what a
  dropped line shows.
- *A lost link or call* is silence too. A partner that ends the call is RD to
  a primary and DISC to a secondary.

The rules come from IBM's own modules (release 5.10) and are checked by
running them. "Wrap tests" are the `$SEWR` tests of DSKT02. "Setup" is the
line card test that the customer setup diskette runs with option 1000 (SRC
CF82).

| Rule | Grade | Evidence |
|---|---|---|
| IOCS 0: 80 receive segment done, 40 transmit segment done, 04 transmit status, 02 receive status, 01 modem or timer; IOL 0 resets 80 and 40. IOL 1, 2, 3 reset bits of IOCS 1, 2, 3; IOCL 2, 3 are the masks of IOCS 2, 3 | VERIFIED | wrap tests |
| IOCS 0 bit 20 is the interrupt request, and IOL 0 20 resets it | INFERRED | the nucleus ends its level 2 handler with IOL 0 20 to the card. `$SECP` takes bit 20 out of what IOCS 0 gave before it writes the rest back with IOL 0 |
| IOCL 0 bit 20 enables the request; 80 and 40 let the two segment bits raise it | INFERRED | setup expects no interrupt without 20. `$SEWR` sets it between two tests |
| A condition raises the request when it comes up while enabled. One that stays up does not ask again after the reset | INFERRED | wrap test 1F leaves timer 1 up and enabled over the reset and expects no second interrupt |
| A condition that comes up while the request is up, and is not yet read by IOCS 0, asks again after the reset | ASSUMED | the modules would lose the event otherwise |
| IOCS 1: 01 frame sent, 04 an ASCII character had bit 80, 08 underrun, 40 data late. IOCS 2: 80 address accepted, 20 idle (15 ones), 10 idle inside a frame, 08 abort, 04 residual bits, 02 frame check error, 01 frame ended | VERIFIED | wrap tests, setup. A limit of 13 or 14 ones fails tests 13 and 1F |
| IOCS 2 bit 40 is overrun: more bytes wait than the card holds, or a new sequence or frame comes while the last one's end still shows | VERIFIED (the bit) / ASSUMED (four bytes) | setup. Its test needs an overrun at six bytes, and wrap test 1F none at four |
| IOCS 3: 80 / 40 data set ready on / off and 20 / 10 clear to send on / off are levels; 08 / 04 clocks lost, 02 timer 2 and 01 timer 1 are latched | VERIFIED | wrap tests |
| IOCL F bit 40 switches IOCL B, IOCS B and IOCS 3 to a second set of lines | VERIFIED (in wrap) | setup. Nothing is connected to them outside wrap |
| The receive address is LSR 34 and the transmit address LSR 37. Main storage goes through ATR group E0. A control storage address counts words, high byte first, and IOCL 4 bits 08 and 04 start at the low byte; IOCL 4 without them, and a count loaded by IOL 4 or 8, start at the high byte | VERIFIED | wrap tests, setup |
| The address byte is sent from IOCL 9 and received into IOS A, never into storage; the two frame check bytes are stored | VERIFIED | wrap tests, `$SECP` |
| After the last frame the transmitter sends flags while it stays on | INFERRED | wrap test 18's data |
| With nothing to send the line rests at ones, or at zeros with IOCL D 04 | VERIFIED | setup samples the line |
| A frame starts at the fourth clock, after two leading pads, or three with IOCL D 01 | VERIFIED | setup samples the line |
| Timers: the count is in bits FE of the load and bit 01 picks the range. Timer 1 counts 131.072 ms, or 1.024 ms with 01. Timer 2 counts 131.072 ms, or 1048.576 ms with 01, and starts again by itself until IOCL 5 00 | INFERRED | setup measures them against each other. Its bounds are loose; the units fit IBM's constants for 3, 16 and 32 s |
| IOCL E without 80 turns the receiver off and clears IOCS 2 | VERIFIED | setup |
| The wrap clock runs at 1.12 ms a bit | INFERRED | the wrap tests pass from 1.1 to 1.3 ms, and setup's underrun test up to 1.14 |
| In wrap, data set ready follows after 60 fast timer units, or at once with IOCL F 80; a stopped clock is lost after 5 | ASSUMED | within what the wrap tests and setup accept (at most 62) |
| In wrap on the IOCL F 08 clock without IOCL F 80, the data arrives eight bits late | INFERRED | setup's tests pass with 6 to 10 bits |
| IOS 1 reads 30, the EIA/V.24 card | INFERRED | setup's table of card types; setup then shows the line as SLCA, EIA/CCITT |
| The modem: data set ready follows data terminal ready, clear to send follows request to send, 9600 bit/s | ASSUMED | a plain nonswitched line |

Synchronous characters (IOCL D and E without 10) are modelled as far as the
wrap tests and setup go. No line runs them: only wrap mode does.

| Rule | Grade | Evidence |
|---|---|---|
| The card sends the pads and two syncs itself, and after the last character a pad of ones, or two with IOCL D 01. IOCS 1 01 comes with the first bit of the last pad | VERIFIED (pads) / INFERRED (01) | setup and wrap tests 0F, 10 and 1C sample the line. 0F reads up to IOCS 1 01 and expects both pads |
| With IOCL E 04 the sequence's end shows one character later, and after an ENQ too, as 08 and then 01 | INFERRED | wrap tests 08 and 0B need the end after IOCS 1 01, and 08 and 01 for an ENQ |
| A new IOL D 80 drops an unfinished sequence, its IOCS 1 01 too | INFERRED | wrap test 08 |
| Bit 08 of the mode is ASCII, seven bits and odd parity, else EBCDIC | VERIFIED | setup |
| A text ends with ETX or ETB and a block check: CRC-16 in EBCDIC, an exclusive OR in ASCII. A bad check is IOCS 2 02. ENQ is IOCS 2 08. NAK, EOT and the character after a DLE end a sequence outside a text | VERIFIED | setup, `$SEWR` test 11's data |
| The check bytes are not stored, and are not sent when IOCL E is in SDLC mode | ASSUMED / INFERRED | setup's raw bits for an SDLC receiver have none |
| After DLE STX the card puts the DLE in before the text's end | VERIFIED | setup samples the line |
| It doubles a DLE in such a text, and the receiver takes both kinds out | ASSUMED | the BSC rule |
| A long text gets two syncs every second, or every half second with IOCL D 03 | INFERRED / ASSUMED (half a second) | setup counts them |
| IOCL E 02: the address must come twice and match IOCL A, bit 20 apart. The search starts after a reset or an EOT and IOCL 4 20 keeps it | VERIFIED | setup |
| Timer 2 does not show in that mode, and ends the search | INFERRED / ASSUMED | setup |
| IOCL E 09 is X.21 call control: a signal ends with a plus sign, and wrong parity drops it with IOCS 2 02 | VERIFIED | setup, wrap tests 0A and 1B |

Start-stop characters are IOCL D bits 18 and IOCL E bits 50. They too run
only in wrap. IBM's `$SEAS` is the async line module; it was read, not run.

| Rule | Grade | Evidence |
|---|---|---|
| A character is a start bit, eight bits, low bit first, and one stop bit, or two with IOCL D 01 | VERIFIED | setup sends some to the SDLC receiver and compares the bits |
| IOCL D 02 makes the eighth bit parity: odd, or even with 20 | VERIFIED | setup, `$SEAS` |
| The receiver stores all eight bits, parity too | INFERRED | setup and `$SEAS` take bit 80 off before they compare |
| It always checks for odd parity over the eight, whatever the mode: 02 is up after a character with an even number of ones. `$SEAS` looks at 02 only for odd parity | VERIFIED | setup works out the 02 it expects from each byte |
| IOCS 2 04 is a missing stop bit, 40 a character too many. There is no end status | VERIFIED (04, 40) / INFERRED (no end) | setup; `$SEAS` waits for its counts and timers |
| After a missing stop bit the next character starts only from a one. So a break is one character of zeros with 04 | INFERRED | `$SEAS` takes a zero character with 04 as a break |
| There are no pads and no syncs, and IOCS 1 01 comes with the last stop bit | VERIFIED (pads) / ASSUMED (01) | setup |
| With nothing to send the line rests at ones without a status | ASSUMED | |
| IOCL F bit 20 runs the card's own clock, and bits 1C pick its rate: 9600 bit/s with 00, half of it for each step up to 75 with 1C | VERIFIED (20) / INFERRED (rates) | `$SEAS` loads 7 less the rate code. The line does 75 to 9600 bit/s, eight rates, and `$SEAS`'s timeouts come to 69 to 79 bits at seven of them. At 300 it is 118, so that step is the weakest |

The station's own rules:

| Rule | Grade |
|---|---|
| The guest is the secondary after 1 s of listening with an address loaded | ASSUMED (the second) |
| Between the frames of one transmission, up to the one with the poll or final bit, it sends flags. Idle there makes `$SECP` end its reception, and the next frame is lost | VERIFIED (no idle) / ASSUMED (four flags) |
| As a primary it waits 3 s for an answer, repeats 7 times, polls every 250 ms when idle, and then ends the call | ASSUMED |
| It keeps an I-frame until the guest acknowledges it. As a secondary it sends the last answer again when the guest repeats a command | the SDLC rule |
| A full send queue of the link is RNR; the frame refused is not acknowledged | the SDLC rule |

**Not modelled.** ITB, and parity errors in BSC. BSC, X.21 and start-stop
characters on a line, outside wrap. The station's state is not in a
checkpoint; the card's is (version 56).

**Tests.** `tests/LineCardTests.cpp` and `tests/SdlcStationTests.cpp` check
the rules with our own data. `tests/LineCardModuleTests.cpp` runs IBM's
modules on the CSP core from `SIM36_DSKT02`, and is skipped without it:

- The wrap tests 01, 03, 04, 05, 08 to 20 of `$SEWR` to `$SEWR5`: every one
  that needs no connector on the cable. With wrong frame checks tests 09, 14
  and 20 fail, as they should.
- `$SECP` and `$SECS` against the station and a scripted partner: XID, SNRM,
  I-frames both ways, the modules' own polling, frames lost and damaged in
  both directions, silence, and a full send queue.

`selftest_5362_line` IPLs the setup diskette with option 0000 with the card
fitted. It ends with the same SRC as without. `selftest_5362_line_setup`
takes option 1000: the checkout tests the card, and the setup must run to its
end. Nothing of IBM's code is changed for it.

By hand, `test/ssp-install-5362.py --line` installs SSP on the machine with
the card (section 21.3): the setup and the Reload both test it. It goes from
power-on to a signed-on session.

`slca_link_5362` (`test/slca-link-5362.py`) runs SSP 5.1 on this machine
against a local QA concentrator, in both roles. It needs the ROS, a QA
concentrator and, in `SIM36_SLCA_DISK`, a disk image prepared as the script's
head says; without them it is skipped. SSP loads the line module itself: `ENABLE` puts `$SECP` or
`$SECS` into control storage, by the role in the line member.

- As the primary, calling the concentrator's PING service: XID both ways,
  SNRM and UA, the session group started with one active session, I-frames
  both ways without a repeat, `DISABLE` (DISC, UA) and `ENABLE` again.
- As the secondary, called by `sim36_snusnu_probe`: XID, SNRM and UA, I-frames
  both ways, a hang-up and a second call.
- After a restore or a lost link the primary polls seven times in vain, and
  within half a minute the system console holds `SYS-8450`. Option 0 calls
  the partner again.

By hand, an SSP 5.1 disk generated without the card was IPLed with option
0000: the sign-on panel, the SRC and the MSP's instruction count are the same
with the card and without it.

## 19. Verifying the self-test diskettes

The 5362's customer setup diskette now runs on the microcode CSP from
power-on. It runs the self tests of every device: the work station
controller, the console, the data storage attachment, the fixed disk and
the diskette drive. It loads the work station controller's own code, and
brings up the Configure-Customize program on the system console. Answered
to the end, with the two continuation diskettes put in when it asks, it
writes the configuration to the fixed disk and runs the checkout program to
its end. This section is how to run it yourself.

### 19.1 What you need

Both of these are IBM's and are not part of SIM/36:

- **The 5362 IPL ROS**, `8264791.bin`. [firmware.md](firmware.md) says where
  SIM/36 looks for it and how to fetch it from bitsavers.
- **The customer setup diskette DSKT01** as an ImageDisk capture. Release
  5.10, `S36_130_DKST01_1.IMD`, is in bitsavers' System/36 release 5 set.
  SIM/36 reads ImageDisk files itself, with their deleted-data marks, which
  the diskette's label track needs. A flat image loses those marks; SIM/36
  puts the ones of the deleted labels back at insertion.
- **For the whole setup, the continuation diskettes DSKT02 and DSKT03**
  (`S36_131_DSKT02_2.IMD`, `S36_132_DKT03_3.IMD`) from the same set.

### 19.2 Running it

`images/selftest-5362.sim` is a template. Put the diskette capture next to
it, and the ROS where [firmware.md](firmware.md) says, then:

```text
sim36 -c images/selftest-5362.sim
sim36> ipl
```

Watch the console with `show console screen`, or connect a TN5250 client to the
station multiplexer (127.0.0.1:2300). The template does the setup guide's
checkout, which on the real machine is: key in Service, panel function 3,
IPL option 1000. For SIM/36 that is:

| Setting | What it does |
|---|---|
| `set machine csp-type microcode` | the 5362 with its own microcode (see below) |
| `set machine ipl-source diskette` | IPL from the diskette |
| `set machine ipl-option 1000` | the panel's IPL option: the customer setup checkout |
| `create disk0 selftest-5362-disk.img 30M --yes` | a fresh blank 30 MB fixed disk every run |
| `attach diskette0 S36_130_DKST01_1.IMD` | the diskette, **read-write**: the setup writes its diagnostic cylinder. An ImageDisk capture changes only in memory; the file is never written. Attached `ro`, the diskette's own test fails on the write-protect status. |

`set machine csp-type microcode` also changes the defaults that belong to the
Advanced/36: the model becomes `5362`, with its 2048K of main storage. A model
you set yourself stays. `set machine csp-type advanced36` changes them back.

The setup takes a long time before the console shows anything: about
450 million CSP instructions of device tests and loading, and the menu is
complete at about 475 million, which SIM/36
runs in well under a minute on a current host (the guide gives the real
machine 10 to 20 minutes). The screen then clears and the menu appears.
`show csp` shows the panel SRC, the CSP/I and the attachments at any
point. `trace ws` logs every twinax message to the console.

At the menu, `type console 18` and `send console Enter` (or a TN5250
client's Enter) choose United States; the controller echoes the digits in
the option field, and the setup goes on to its next menu, the keyboard
character set selection. The console's keyboard is the code set the
controller's code expects (§18.3): digits, letters, space, hyphen, comma,
period and Enter so far.

Answered to the end as a US customer would, the program takes, after 18:
keyboard 23, location 3, then 1 three times to confirm the configuration
and features shown and to install nothing more. It then asks for diskette 2,
diskette 3, diskette 2 and diskette 3 again: at each request `eject
diskette0`, `attach diskette0 <capture>` and Enter. It writes the configuration
to the fixed disk while it shows a processing screen (the longest wait,
about 170 million instructions after the second diskette 2), reports it
complete, and asks for diskette 1 back. With DSKT01 in again, Enter starts
the checkout program. Its menu offers work station checkout (1) or ending
the checkout (2). After 2 the guide says to remove the diskette and power
off: the setup is done. That point is about 1.74 billion instructions from
power-on, some four and a half minutes, and the fixed disk then holds about
3000 written sectors (`show csp` counts them).

**On a 60 MB machine with a 6157** (`create disk0 <file> 60M`, `attach
tape0 <file> new`) the same answers reach a checkout menu with a third
option, the tape. Choosing it (2) runs the 6157 checkout, which asks you
to work the hardware. When it wants the wrap connector, use `set tape0 wrap
on`. When it wants the drive back with a scratch cartridge, use `set tape0 wrap
off` and `attach tape0 <file> new`. When it wants the cartridge protected, use
`eject tape0` and `attach tape0 <file> ro`. Press Enter after each. Attn after
the success screen returns to the menu, where 3 ends the checkout (section 18.7 has the
table). The 60 MB and two-drive (120 MB) machines without a tape take
exactly the 30 MB answers.

With **IPL option 0000** instead, the same diskette runs the fixed-disk
problem determination. It ends with a processor wait and SRC 194F on the
panel ("no failure found" for drive A; 195F for drives A and B on a
two-drive machine, §18.6). That is also correct behaviour.

### 19.3 The gate

`ctest -R selftest_5362` (label `firmware`) runs option 0000, option
1000 and, since section 18.11, option 1000 on a 60 MB machine with an empty
tape drive (the configuration a 6157 is sold with), which must pass its
device walk and reach the same menu by 580 million instructions. Option 0000 must
end with SRC 194F, and option 1000 must count down with five digits
(the console is looked at every million instructions from 330M to 480M,
and each new pattern of reverse-image blanks is a digit) and reach the
menu, with the CSP
running, the controller's code running on the CSP/I, and a full screen with
the cursor on the option field. The setup run then types 18 and Enter
and checks that the option field echoes 1 and 8 where the cursor was, and that the next menu replaced the first: three keys delivered, a
full screen again, and the cursor on another row. It is skipped (77) unless
`SIM36_FIRMWARE_5362` (or `SIM36_FIRMWARE_MEDIA`) and `SIM36_DSKT01` name
the ROS and the diskette capture. `SIM36_SELFTEST_KEEP` keeps the monitor
output. The checks read machine state only; no IBM screen text is in the
repository. It takes about three minutes.

`ctest -R selftest_5362_setup` (labels `firmware` and `slow`, so `-LE slow`
leaves it out) answers the whole setup. It runs option 1000 to the menu,
saves a snapshot there, and then loads that snapshot in a second run that
answers every screen and changes diskettes as in 19.2, looking at the
console every 10 million instructions. Every answer must bring a new
screen. The two requests for diskette 2 must match, and so must the two for
diskette 3. At the end the CSP must still be running, all 21 keys must have
reached the controller, and more than 1000 sectors must be written on the
fixed disk. The gate prints how long each step took to settle. It is
skipped unless `SIM36_DSKT02` and `SIM36_DSKT03` also name the captures. It
costs about four and a half minutes.

`ctest -R selftest_5362_tape` (labels `firmware` and `slow`, same media)
is the 60 MB machine with a 6157 and a blank cartridge. A first run takes
option 1000 to the menu and saves a snapshot, which carries the cartridge.
A second run loads it, checks that the cartridge came back, answers the
whole setup and chooses the tape checkout. It plugs the wrap connector in
and out, gives the drive a fresh scratch cartridge and then puts it in
write-protected (19.2). Then it presses Attn and ends the checkout with 3.
Every step must bring a new screen. No tape step may end on a checkout
error, whose option field takes the cursor to row 23. All 27 keys must
reach the controller. More than 1000 sectors must be written. The drive
must report at least two motions, and the scratch cartridge on the host
must have been written. It costs about five and a half minutes (5 min 22 s
on the development host, 2.1 billion CSP instructions in the second run,
24 MB of memory). It is opt-in like `selftest_5362_setup`: `-LE slow`
leaves it out.

### 19.4 Not there yet

- **The rest of the keyboard.** The station is an InfoWindow 3477 with its
  122-key typewriter keyboard (§18.3): letters, digits, Enter, the PF
  keys, Attn, Sys Req, Tab, Backspace, Field Exit and the other editing
  keys and the shifted punctuation have their codes. The keyboard is the US
  one; `send console <hex>` presses any code by hand.
- **The countdown.** During checkout the processor draws a large digit,
  seven rows by eight columns of reverse-image blanks, in the middle of
  the console. Each pass polls the console until it answers with power-on
  status (one status frame); after the digit it waits about three seconds
  and resets the display, which then clears its screen and stays silent
  for 9 s (§18.3). SIM/36 shows 5, 4, 3, 2 and 1, first drawn at about
  344M, 363M, 403M, 422M and 447M CSP instructions.
- **National characters** in the menu's country names show as other
  characters. The menu writes each name in its own national code page, and
  the console shows code page 500.
- **DSKT02 and DSKT03** are continuation volumes that DSKT01 loads; they do
  not IPL on their own.
- **Work station checkout** (option 1 on the checkout menu) shows the
  console's port and address; Attn returns from it to the checkout menu
  (§18.3, the station's keyboard).
- **After the setup**, the guide's next step is an IPL from the fixed disk
  the setup wrote. That IPL passes the work station adapter's error-checks
  test and stops at SRC 0015, as expected with no SSP on the disk yet
  (§18.8). The 60 MB and two-drive disks stop there too.
- **The tape's data path.** The checkout's tape test runs the drive's self
  tests, a retension and an erase; it moves no blocks. The block transfer
  rules of 18.7 are still only exercised by the unit tests and the
  research harness.

## 20. Displaying and altering storage on a running system with the monitor

The 5362's panel function 7, Console Alter/Display, is run from the system
console with the keylock in Service; it displays and alters main storage,
control storage, disk storage, the I/O controller's storage and the MSP
registers. It is a CSP microcode utility loaded from disk, not panel-card code
(§18.9), so the panel only starts it and SIM/36 does not emulate it: it runs
unmodified once an SSP system runs on the microcode CSP. The best-documented
field use of the service aid is recovering a lost sign-on by reading the
security file off the disk — the aid displays the word of main storage that
holds the security file's disk address, then displays that disk sector, whose
records hold the stored sign-on data.

SIM/36's monitor does everything that aid does, and more, on any running
system — a volume `autoinstall` built, or a real volume attached with an
overlay so the file on disk is never touched. This section is the generic
capability, not a credential recipe.

**Main storage.** `dump <addr> [len]` displays it; `poke <addr> <bytes>` alters
it; `findmem <hex>` searches it — the aid's "Alter/Display Storage" with a
search the aid does not have.

**Disk storage.** `vtoc [system|user]` lists the volume's files and where each
one lives; `show lib <name>` lists a library's members; `show disk0 sector <n> [count]`
displays a disk sector; and `write disk0 sector <n> <byte-offset> <hex bytes>` alters one —
the disk-storage counterpart of `poke`, and the aid's "Alter/Display Disk
Storage". A read-only attach refuses the alter; an overlay accepts it and keeps
it in memory, so a licensed volume is never changed on disk.

So the goal the aid is used for — find the file that holds the sign-on data
from a pointer in main storage, read its disk sector, and, to reset a lost
sign-on, change it — is `findmem`/`dump` to locate the pointer, `vtoc` to find
the file, `show disk0 sector` to display the record, and `write disk0 sector <n> <off> <hex>` to
change it. The monitor adds what the panel and the aid cannot: `findmem`
searches, `whereis`, `show lib` and `vtoc` name what is where, and `break`/`watch` stop
the machine when a chosen word is used or changed.

**Why a disk-sector alter was added.** The monitor already displayed disk
sectors and displayed and altered main storage (`dump`/`poke`), but
it could not alter a disk sector — the one thing the aid's "Alter/Display Disk
Storage" does that SIM/36 could not. `write disk0 sector` closes that gap: it is
to `show disk0 sector` what `poke` is to `dump`.

**What still waits.** Function 7 itself — IBM's own Console Alter/Display —
runs from the console and needs an SSP system on the microcode CSP, which is
not there yet (the disk IPL route is in progress). On the native CSP, running
the aid end to end needs a signed-on console session; that path is the sign-on
work, not this track's. Until then the monitor tools above are the equivalent,
on both kinds of CSP.

### 20.1 The gate

`test/alter-display-recovery.sh` runs the generic procedure on a running SSP
system and checks the round trip: it alters a disk sector and reads it back,
and alters a word of main storage and reads it back, confirming the monitor
displays and alters both. It needs a volume: `SIM36_RECOVERY_VOLUME` (any SSP
volume; attached with an overlay) or the volume `autoinstall` builds via
`SIM36_AUTOINSTALL_MEDIA`. Without one it exits 77 (SKIP). Label `autoinstall`.

## 21. Installing SSP on the microcode CSP

This is the route from a blank disk to SSP on a 5362 that runs IBM's own
microcode: the customer setup writes the CSP's part of the disk, a Reload
(panel function 2) installs SSP from its diskettes, and an IPL from the
disk (function 1) starts it. The steps and panels are the ones the native
CSP's install shows ([Installing SSP 5.1](installing-ssp-5.1.md)); what
differs is how the machine is driven: through the operator panel and the
diskette drive, as on the real machine.

`autoinstall r5.1-csp` does all of this by itself, from the media it downloads
([autoinstall.md](autoinstall.md#installing-on-the-microcode-csp)). The rest of
this section is the same route by hand.

### 21.1 What you need

All of it is IBM's and not part of SIM/36:

- the 5362 IPL ROS and the customer setup diskettes DSKT01-03, as in §19.1;
- SSP 5.1's 8-inch volumes (5727-SS1 R5 M1, the 5360/5362 media; the
  5.25-inch 5727-SS6 set of [Installing SSP 5.1](installing-ssp-5.1.md) is
  for the 5364) as ImageDisk captures: S36_144 to S36_154 in bitsavers'
  `System/S36_R05.zip`, volume n being S36_(143 + n). The same zip holds the
  R5 M0 set from S36_158 on, which `autoinstall r5` uses; the gate tells the
  two apart by the level in each volume label. The base install reads
  volumes 01, 02, 05, 06 and 07.

### 21.2 Running it

`images/ssp-install-5362.sim` is a template. It sets up the machine as
`images/selftest-5362.sim` does and IPLs the setup checkout; the rest is
typed at the monitor (or replayed with `do`). Configure-Customize writes part
of its result for the customer engineer into the machine rather than the disk
file, so the setup, the Reload and the disk IPL belong in one session, or
continue from a checkpoint (`save snapshot` / `load snapshot`), which carries
the disk with it.

1. Answer Configure-Customize to the end of its checkout (§19.2).
2. Put SSP volume 01 in and Reload. The panel's keys are refused while
   the machine runs, so stop it first if the setup is still running:

   ```text
   stop
   eject diskette0
   attach diskette0 <volume 01>
   set panel function 2
   press panel load
   stop
   ```

   `press panel load` starts the machine; `stop` hands the monitor back so
   that `step` (or `start`) runs it on. The Reload loads the CSP microcode
   from the disk, then SSP's IPL program from the diskette, and comes to the
   generation and reload sign-on panel about 560 million CSP instructions
   later. The user ID is filled in; Tab moves to `Load functional
   microcode?`.
3. Type `N` and Enter, then Enter on the messages panel. SSP formats its
   part of the disk (a single write of some 54,000 sectors, several hundred
   million instructions) and reads volume 01.
4. When the panel asks for the next volume, `eject diskette0`, `attach diskette0`
   that volume, and Enter: 02, then 05, 06 and 07. A wrong volume
   gets an out-of-sequence message and the request again. Each volume takes
   up to about 260 million instructions.
5. After volume 07 SSP finds its phase 1 IPL program in the new library,
   copies it into the disk's IPL region, and the messages panel says the
   reload and generation are complete and an IPL from disk is needed. The
   whole Reload, from Load to here, is about 2.3 billion instructions. IPL
   the disk:

   ```text
   stop
   eject diskette0
   set panel function 1
   set panel data 0000
   press panel load
   stop
   ```

   `set panel data 0000` keys option 0000: the machine was set up with the
   setup's option 1000, which the disk IPL refuses (§18.10).

The CSP loads its code from the disk, runs its device tests (the SRC
steps through CF61 to CFD2), starts SSP's IPL program on the MSP (201C,
then 1111 at about 520 million instructions), and SSP shows its IPL sign-on
panel. From there it is an SSP IPL as on the native CSP. Sign on as
[Installing SSP 5.1](installing-ssp-5.1.md) does on the native machine:

```text
type console OPER
send console tab
send console tab
send console tab
send console tab
type console 121687
type console 120000
send console Enter
```

The date and time fields fill and the cursor moves on by itself. A
TN5250 client on the console is given only the field the cursor stands in
(§18.3), so it can fill one field at a time; on the multi-field sign-on
panels (the Reload's and the IPL's) move between fields with
`send console tab` at the monitor. SSP's IPL
procedure rebuilds its files and comes to the main help menu, the cursor
in its command field, within about 100 million instructions. `STATUS` and
Enter show the session's status; `CATALOG` lists the disk on a 27 x 132
screen, and Enter at its prompt brings the menu back. `show console screen`
then shows 27 rows of 132; a TN5250 client on the console needs a
27 x 132 terminal type to show them (`tn5250 env.TERM=IBM-3477-FG ...`,
RUNNING.md "Screen size: 24x80 or 27x132").

CATALOG's heading lines once carried pieces of other headings. The cause
was the 21ED scan's late hit (§18.5): SSP read the heading message
member's sectors one sector late, and on a disk installed before that
fix the lines draw clean too, so the install was never at fault; stage 5
of `ssp_install_5362` checks that the heading rows stay blank where the
pieces landed.

`show console screen` shows the console at any point; `trace disk` counts what
the microcode's diskette card read; `show csp` shows the panel SRC and the
disk's written sectors; `extract snapshot` writes a checkpoint's disk to a
host file for the volume tools.

The route needed these attachment rules, each graded in §18: the LM byte
order (18.4), the coupler's op end by tag bit (18.2), the DSA's
continuation without IOL 0 (18.1), the 21ED's sector count and its
registers after a transfer (18.5), the scan that misses keeping its
arguments and the in-step scan storing nothing (18.5), the in-step write
that repeats a few moved bytes (18.5), and the modelled panel's keyed IPL
option (18.10). From the sign-on on it needed the display station's two
searches, its 2000- and 3696-position presentation spaces, Write Control
Data's second byte, Load Shadow Cursor and Move Data a byte at a time, and
the adapter's ninth count bit on transmit (18.3).

### 21.3 The gate

`test/ssp-install-5362.py` (ctest `ssp_install_5362`, labels `firmware` and
`slow`) runs the route in seven stages, each from the checkpoint the one
before saved: the setup to its menu, Configure-Customize and the Reload to
the sign-on panel, the Reload through every volume to generation complete,
the disk IPL to the IPL sign-on panel, and the session: the first sign-on to
the main menu, `STATUS`, then `SYSLIST CRT`, `CATALOG` and Enter at its prompt (with a printer on the cable SSP lists to the spool file by default). It checks machine state only: SRC and run
state, the cursor, how full the screen is, whether each step changed it,
the volume requests' common layout, the diskette traffic, that the IPL
sign-on panel waits with the cursor in a field while SSP runs on the MSP,
that the filled sign-on fields move the cursor on, that Enter leads to a
menu waiting in a field with every key delivered, and that the command's
display replaces the menu and waits with the cursor back in the command
field. `CATALOG`'s listing has to be on a 27 x 132 screen (the status
line's size, 27 rows of 132 drawn, text past column 80, the cursor below
row 24, waiting), and Enter has to bring the menu back at 24 x 80 with the
cursor in its command field. A sixth stage signs on from the IPL checkpoint
at a stand-in terminal on a TWX1 cable (`sim36_twx1_terminal`), after
unplugging and replugging it, and has to reach the same menu. A seventh
stage formats a diskette with `INIT ...,FORMAT` and another with `FORMAT2`,
saves a library to each, ejects it, and in a second run from the session
checkpoint restores the library from the image (`FORMAT`) or from the
exported ImageDisk file (`FORMAT2`). It checks the image's size and labels
and the VTOC. From scratch the gate takes about 15 minutes. With
`--line`, which ctest does not run, the machine has the communications line
card and the run ends after the session. With
`SIM36_SSP_INSTALL_CHECKPOINTS` set to a folder it keeps each stage's
checkpoint there and a later run starts from the last good one. It needs
`SIM36_FIRMWARE_5362`, `SIM36_DSKT01`..`03` and `SIM36_SSP_MEDIA` (the folder
with the SSP volumes); without them it is skipped (77).

## 22. Waiting loops and the idle machine

Nothing in this section changes what the guest sees. Guest time, instruction
counts and checkpoints are the same as when every instruction runs.

### 22.1 Loops that only wait

Most of what the microcode runs is waiting. After an IPL three quarters of the
CSP's instructions are one loop of 19 on its main level, which looks for work.
The CSP/I of the work station controller runs a polling loop of some 460.

`CspWaitingLoop` finds such loops and the core (`CspCore`) sleeps through them.
It watches the main level's steps. When the level is back at the same
instruction with everything as it was, the steps in between are a loop, and
the next pass does the same again. That holds only if a pass:

- leaves the level's registers, its conditions and every control storage word
  as they were (other values in the middle of a pass are fine);
- runs only branches, immediates, arithmetic, shifts, control storage loads and
  stores, the processor senses and loads that read or change what the watch
  compares, and the I/O senses a card calls steady;
- does no other I/O, no main storage access, reads no clock and no MSP register;
- is no longer than 1024 steps.

Asleep, each step moves only the time and the instruction count. The registers
and the words the loop stores into are behind. Before anything looks at them or
changes them, the core *settles*: it runs the steps of the unfinished pass
without time or count, and goes on at the exact instruction.

When the CSP and every CSP/I sleep, the run loop passes all steps up to the
next event in one.

### 22.2 What wakes a processor

| What happens | How the sleeping core meets it |
|---|---|
| a level 1-5 request, or the timer's latch | `stepAsleep()` looks at `levelRequests()` after each clock tick. If this step of the loop would take the request, the core settles and takes it at this instruction. In a part with interrupts off the loop goes on |
| the 8-ms timer, the CSP IL5 latch | `CspProcessorControl::quietSteps()`: steps passed in one end before they come |
| interrupts on or off, a level change | only the processor's own instructions do it. Each step has noted whether it takes an interrupt. A handler runs awake |
| the level 5 enables | the processor's own instructions. They ask the cards again (`Channel::askAll`), so a request that waited for the enable is seen |
| the MSP's level 5 request | `MspBridge::levelFiveOffered()`: no steps are passed in one; the bridge sets the latch, as above |
| other MSP activity | the MSP runs its instruction after every 4 steps as always. A synchronisation that is due (`synchronisationPending()`) ends the passing. No loop that sleeps reads main storage or an MSP register |
| a store into control storage by this processor, the other one, a card, the monitor | `ControlStore` tells its listener before the change, and the core settles if the loop reads or writes the word. The words are private to one small class with no other way in, so new code cannot miss it |
| control storage loaded, cleared, restored | the same listener. Loading goes word by word; the other two make the core settle and forget its loop |
| a cycle steal from control storage | `Channel::cycleStealControl` and `BusCoupler::transfer` settle first |
| a card uses the CSP's registers | `Channel::lsr` and `setLsr` settle first; a change also ends the watch for a loop |
| an interrupt handler changes the main level's registers (MVR) | a handler runs awake. A watch compares the registers when the main level comes back, and a known loop compares them at its home |
| a card falls due | `Channel::quietSteps()` ends before `nextDue()` |
| a coupler command from the CSP/S | settles the CSP/I first (`LinesAfter`), since IOS 2 at F0 can change |
| a block over the coupler, from either side | settles both processors |
| the CSP/I's or the adapter's next event | the coupler's `nextDue()` |
| a machine check, a PEB bit | `machineCheck()` settles first; a request for the machine-check level ends the sleep at the next step |
| a stop, a reset | settle first; a reset forgets the loop |
| a key, a diskette, a cartridge, a line, the panel, a monitor command, `poke` | all act between two runs. Every run ends with both processors awake and up to date, and starts by asking every card |
| a checkpoint | between runs too; saving settles in any case, so the format is unchanged |
| a trace, the history, a breakpoint, an event condition, a control storage watch | the processor does not sleep while it has one. One set during a run ends the sleep |

Code that runs inside a run and uses a main level register or a control
storage word, or changes what a steady sense answers, has to call
`CspCore::settle()` before it. `setSkipWaiting(false)` on the control processor
makes every instruction run, to compare the two.

### 22.3 The tests

`tests/CspWaitingLoopTests.cpp` runs two machines in step, one that sleeps and
one that does not, and compares everything a checkpoint holds. Each event of
the table arrives at every position of each loop. Further cases are made by
chance; `SIM36_WAITING_LOOPS=100000` runs that many of them.

### 22.4 The idle machine

Once the guest has only waited for 30 seconds of guest time, `start` and `ipl`
hold it to real time and the host rests in between. Waiting means: the MSP
stands still, the CSP sleeps but for its timer, and no card has work
(`MicrocodeControlProcessor::lastRunWaited`, `IdleWatch`). Every 15 to 30
seconds an idle SSP has the CSP do some 3 ms of work by itself. Such a short
chore does not count (`lastRunCspOnly`).

- SSP's waits within a job pass at full speed: the longest seen was 11 seconds.
- A key, a client, a monitor or GUI command and `stop` end the rest at once.
  The guest then runs at full speed for a second of its time. If it does any
  work, the 30 seconds start again.
- `wait idle` answers once the guest is idle in this sense.
- The guest's clock: up to 0.6.1 an idle guest's time of day ran more than a
  hundred times too fast. Now it runs at the right speed once the machine
  rests. It still gains while the guest works, and up to 30 seconds each time.
- A guest timer of more than 30 seconds on an otherwise idle system now
  takes its real time.
- `step` never rests, nor does a machine that an `autoinstall` runs.
- With a partner on the communications line or a terminal on a TWX1 cable the
  real-time rules of sections 18.12 and 18.3 hold, as before.
- While a trace, the history, a breakpoint, an event condition or a control
  storage watch is set on the CSP, the machine does not rest.
