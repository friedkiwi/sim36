# Communications lines over snusnu

SIM/36 can attach an emulated System/36 communications line to a
[snusnu](https://github.com/friedkiwi/snusnu) concentrator, the hosted SNA
network.  The emulator connects to the concentrator as a small router with one
station, the System/36, and carries its SDLC traffic (XIDs, link activation,
PIUs and disconnects) as snusnu circuits.  The emulated line finishes the SDLC
sequencing, polling and retransmission itself; only whole PIUs cross the
network.

The guest side is the SDLC line model behind SVC 44: the System/36's
communications requests (line open, enable, XID, SNRM, TEST, write,
disconnect) are answered as an Advanced/36 answers them, and a line with a
snusnu attachment carries them over the link.  A line connects when SSP
opens it (the first step of `ENABLE`), not at IPL, and disconnects when SSP
detaches it (`DISABLE`).  `sim36_snusnu_probe` exercises a link
without a guest; see "Testing a link" below.

On a 5362 with the microcode CSP the guest side is IBM's own line microcode on
the communications line card instead; see
[The microcode 5362](#the-microcode-5362).

Every machine has line 1 by default, with nothing connected: SSP can define,
open and enable it, and calls on it go unanswered as on a real line whose
modem has no partner.  `ENABLE` of an APPC subsystem on it completes, and
`STATUS SUBSYS` shows the subsystem enabled and not communicating.  `set line1 none` removes it; `set line<n> sdlc` adds
another.  See "Lines with nothing connected" below.

## Configuring a line

Each line, `line1` to `line8`, is configured with `set` before IPL.  The
snusnu settings are the host side of a communications line, the same line
`set line<n> sdlc` defines (see RUNNING.md): any `snusnu` setting defines the
line as an SDLC line when it is not defined yet, and `set line<n> none`
removes the line with its link.  The concentrator URL is optional: without one the line uses the public snusnu
concentrator, `wss://snusnu.crusty.computer/router/v1/ws`, as snusnu's own
router does.

```
set line1 snusnu-token env:SNUSNU_TOKEN
set line1 snusnu-cp SIM36
```

| Command | Meaning |
| --- | --- |
| `set line<n> snusnu on` | Attaches the line to the public concentrator (any other `snusnu-*` setting does too). |
| `set line<n> snusnu <url>` | Uses another concentrator.  `wss://` is required; plain `ws://` is accepted only for `localhost` or a loopback address (`127.0.0.1` to `127.255.255.255`, `[::1]`).  The URL may not carry a user name, password, query or fragment: the token goes only in the `Authorization` header. |
| `set line<n> snusnu off` | Detaches the line from snusnu.  The line stays, with nothing connected. |
| `set line<n> snusnu-token env:NAME` | Reads the router token from environment variable `NAME` when the line is enabled. |
| `set line<n> snusnu-token file:PATH` | Reads it from the first line of `PATH` (relative paths resolve like other file arguments). |
| `set line<n> snusnu-token <token>` | Takes the token typed in place.  It is held in memory for this session only (see below). |
| `set line<n> snusnu-token none` | Forgets the token or its source. |
| `set line<n> snusnu-ca-file <path>` | Trusts the certificate authorities in a PEM file *instead of* the platform's store, for a concentrator with a private CA.  `default` returns to the platform store. |
| `set line<n> snusnu-cp NETID.CP` | The System/36's control-point name, used until the guest's own XID3 names it.  A `NAME` alone joins the NETID the concentrator assigns.  `none` clears it. |
| `set line<n> snusnu-partner NETID.NAME` | The station a guest call connects to: a CP or LU name published on the network, or a concentrator service.  The default is `SNUSNU.PING`; see [The partner](#the-partner). |
| `set line<n> snusnu-partner none` | The line has no partner and only answers incoming calls. |
| `set line<n> snusnu-partner default` | Returns to `SNUSNU.PING`. |

`show devices` (and `show config`) lists each line with what is connected to
it and, for a snusnu line, its settings; `save config` writes them back as
`set line<n>` commands (and `set line1 none` when the default line was
removed), leaving out what is at its default: the default line 1 with
nothing connected writes nothing.  `set line<n> snusnu off` keeps the line,
with nothing connected, and its snusnu settings; `save config` writes those
settings followed by `set line<n> snusnu off`.
A snapshot keeps the lines but not their snusnu settings: a loaded
snapshot's lines take this session's settings, the partner included, for the
same line numbers.

### The router token

The token is the router credential from the concentrator's router page.
The public concentrator requires one; a line with its own URL and no token
connects without an `Authorization` header.  The token grants the router's
NETID on the network, so SIM/36 never shows or stores it:

- `show config` prints only where it comes from (`env:SNUSNU_TOKEN`,
  `file:/path`, or "entered, not shown");
- `save config` saves an `env:` or `file:` source, never a typed token (a
  comment marks that one was entered);
- snapshots carry only which lines exist and their protocol, never a
  snusnu setting; loading a snapshot keeps the session's snusnu settings
  for its lines;
- panic dumps contain the configuration replay, so the same rule applies;
- a command line carrying a typed token is not added to the console
  history, and is echoed masked when it comes from a command file;
- link messages and errors never include it.

Prefer `env:` or `file:`.  A file should be readable only by you
(`chmod 600`).

### Names

The concentrator assigns the router a NETID.  The System/36's CP name must
be in that NETID: SIM/36 publishes `NETID.CP` as a control point and as an
LU 6.2 location (the System/36's LU name is its CP name), and the
concentrator refuses routes outside the assigned NETID.  The CP name comes
from the XID3 the System/36 sends; `snusnu-cp` supplies it before then, and
must be set for a guest that starts with a null XID.  An APPC (LEN)
subsystem's XID3 names no CP, so it needs `snusnu-cp`; an APPN subsystem's
does name one.

`show comm` shows the name in use.  `(autodetected)` after it means that it
came from the guest's XID3; a name without a label was set with `snusnu-cp`.
When the guest names another CP than `snusnu-cp`, the guest's is used and
labelled.  No name is shown until one is known.

Every route SIM/36 publishes, the CP route and each LU route, is marked
`native_only`.  The System/36 takes only the native circuit profile (XID3
end to end, link activation local), so a snusnu router opens a native
circuit to it: an LLC guest that dials the System/36 gets its whole link on
one native circuit instead of the session profile, which SIM/36 refuses
(snusnu `docs/websocket-protocol.md`, "Native-only routes", and
`docs/automatic-routing.md`, "Native-only CPs").

### The partner

The line calls its partner when the System/36 sends an XID or TEST command
and no call is up, which only a primary station does.  Attaching the line,
or `ENABLE` on a secondary station, places no call.

`SNUSNU.PING`, the default, is the concentrator's own APING service.  It
is under the control point `SNUSNU.SVC`, so SSP's line member names the
remote system `SVC`.  `save config` saves an explicit partner, `none`
included, and leaves out the default.

A configuration file without `snusnu-partner` gets the default.  In earlier
versions such a line had no partner; a primary station on it now calls
`SNUSNU.PING`, and refuses incoming calls as busy while that call is being
placed or is up.  Set `snusnu-partner none` for a primary station that must
only be called.  A secondary station behaves as before.

One line carries one call, to one partner.

### SNUSNU.SVC, the network node server

`SNUSNU.SVC` is snusnu's network node server: the name an APPN end node, such
as an AS/400, gives as its `NETSERVER`.  It keeps the directory of the LUs
its end nodes register, answers their searches, and routes their sessions to
other systems over the one connection (snusnu `docs/automatic-routing.md`,
"SNUSNU.SVC as network node server").  The LU of the same name is snusnu's
5494 printer controller (snusnu `docs/printer.md`).

`set line<n> snusnu-partner SNUSNU.SVC` calls it.  What that gives a
System/36 is narrower than what an end node gets:

- **APPN.** SSP's APPN subsystem always presents itself as a network node,
  not an end node.  snusnu lists CP-CP sessions with it as not supported and
  has you define `SVC` as a non-networking node (CNFIGICF display 28.0,
  option 1), with every remote location defined by hand under it (snusnu
  `docs/s36-ssp.md`, "Not yet supported", and
  `docs/len-and-back-level-sna.md`).  SSP finds no other systems by itself.
- **APPC (LEN).** To reach another System/36, set `snusnu-partner` to that
  system's name; the `snusnu_s36_pair` gate tests this.  The concentrator
  has code that routes a LEN node's sessions on from its `SNUSNU.SVC` call,
  but it has not been run with a System/36.
- **`SNUSNU.PING`** takes sessions only on a call to `SNUSNU.PING` itself.
  Keep the default partner to use it.

### A partner's XID3 on the SDLC line

On the native profile a partner's XID3 arrives with the link fields of the
partner's own link.  SIM/36 rewrites them for the System/36's SDLC line
before the guest sees the XID (snusnu `docs/websocket-protocol.md`, "Link
fields in a relayed XID3"; byte numbers and meanings from *SNA Formats*,
GA27-3136-20, 3.2, XID format 3):

| Byte | Field | On the SDLC line |
| --- | --- | --- |
| 19 bit 1 (X'40') | ABM | Cleared: SDLC runs in NRM. An LLC2 partner sets it. |
| 21-22 | Maximum BTU the partner receives | Clamped to the largest information field the circuit carries from the System/36: the concentrator's `max_information_bytes`, at most 16384. |
| 27 bits 1-7 | Partner's receive window | Clamped to 7. On NRM a value of 8 or more implies modulo-128 sequence counts, and the line runs modulo 8. Bit 0 is kept. |

Only a field beyond the line's limit changes.  Node identity, exchange
state, the link station role and the control vectors cross unchanged.  A
System/36 sends NRM, a maximum BTU of 265 and a window of 7, so an XID3
from another System/36 reaches the guest byte for byte.  A null XID, a
malformed one, or one with a DLC type other than X'01' (non-channel DLC)
is passed through as received.  The `snusnu` trace notes each rewrite.

## Certificates

The connection is always verified: the server's certificate must chain to a
trusted authority and match the host name.  There is no option to skip
either check, and SIM/36 ships no certificate bundle of its own.

| Platform | Trusted authorities |
| --- | --- |
| Windows | The Windows certificate store (Schannel). |
| macOS | The macOS keychain trust settings (Security framework). |
| Linux | The distribution's bundle, found at the first of `/etc/ssl/certs/ca-certificates.crt` (Debian, Ubuntu, Arch, Gentoo), `/etc/pki/tls/certs/ca-bundle.crt` (Fedora, RHEL), `/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem`, `/etc/ssl/ca-bundle.pem` (openSUSE), `/etc/pki/tls/cacert.pem`, `/etc/ssl/cert.pem` (Alpine), plus `/etc/ssl/certs` as a hashed directory. |

`snusnu-ca-file` replaces these with the authorities in one PEM file.

## Connection behaviour

- The link speaks the `snusnu.v2` WebSocket subprotocol and identifies
  itself as `sim36` with the emulator's version.
- It pings every 5 seconds and treats 15 seconds without any frame from
  the concentrator as a lost connection.
- A lost connection ends any call in progress the way a modem drop ends a
  leased line's: the guest is told nothing at once (see
  [A lost connection](#a-lost-connection) below).  The link reconnects by
  itself, backing off from 1 to 30 seconds.  A reconnection is a new
  session: calls are never resumed, the guest's own recovery places a new
  one.
- A refused token (HTTP 401 or 403), a failed certificate check or an
  administrative close by the concentrator is reported as a permanent error;
  the link waits 5 to 10 minutes before trying again.
- An invalid URL or an unreadable token stops the link until it is
  configured again.

One line carries one call at a time.  Calls in both directions are
supported: the guest calling `snusnu-partner`, and other routers (or
concentrator services) calling the System/36's CP or LU name.

## Lines with nothing connected

A line without a snusnu attachment behaves as a 2609 port cabled to a modem
with no station at the other end.  On the `advanced36` model the rules come
from the Advanced/36's own line tasks (the 5360 and 5362 adapter's are in
the next section):

| Request | Secondary line (`+7` = 02) | Primary line (`+7` = 03) |
| --- | --- | --- |
| Line open (PL) | the SSP module `#CARW` runs first and files the line's descriptor on system queue 5F; then `PL+8` = 00 (11 if already open or opening, 10 for a line the machine does not have; 22, 11 or 10 if `#CARW` fails) | same |
| Enable (op 10) | status 10; the read blocks are built; the station waits for a primary to call | status 10 |
| Write (02), disconnect (03) | status 42: the station is not contacted (41 for a write before enable) | status 42 |
| Open station (07) | not taken (never completes) | status 10, 23 if already open |
| XID (04), SNRM (05), TEST (06) | not taken (never completes) | status 21 (timeout) after the IOP's retries: 8 tries at 3 s, 24 s |
| Change XID (0A) | status 10 | not taken |
| Terminate (40), terminate and detach (20) | status 10; pending requests end with 83 | same |

Nothing is ever posted to the guest: no remote station sends anything.
Over a snusnu link the same requests go to the partner instead: an XID or
TEST completes when the partner answers (or with 21 after the same 24
seconds), contact and PIUs from the partner arrive in the line's read
blocks, and a lost link inoperates a contacted station after the station's
own timers (status 81, see below).  A primary's SNRM is answered by the link
itself once a circuit is open, the way a snusnu router answers its own
station's SABME: the station is contacted and the partner is told the link
is ready.  The partner sends nothing back.  Without an open circuit the SNRM
gets 21 after the 24 seconds.  A partner on an LLC (combined) station, such
as OS/400 behind a snusnu router, also sends an XID command of its own after
it has answered the guest's XID.  The link answers that command with the
station's XID and holds the partner's XID as the answer to the guest's next
XID, which does not go out: the guest gets one read per XID it sends.  A
partner XID command that comes before the guest's first XID reaches the
guest as a read.

### A secondary station over a link

These rules are taken from the Advanced/36's internal SDLC line code. The
decodes are in the research notes
(`docs/s36/comms/sdlc-secondary-and-appc-buffers.md`).

- **The station's XID comes from the line open.** It is the line-open data
  block, at `PL+25..27` with its length at `PL+28..29`, when `PL+7` is 90.
  - It is taken when the line is opened, and capped at 222 bytes.
  - Change XID (0A) replaces it for the next enable.
  - The link answers the partner's XIDs with it. The guest is not
    involved, as with the IOP.
- **The station address is `PL+24`.** It is not the enable request's `+12`,
  which SSP leaves 00. The line open files it on the line, the enable gives
  it to the station, and every read block the station returns carries it at
  `+12`.
  - SSP matches that byte against its configured station. With 00, no
    station matches, and SSP ends the line task with MIC 2115.
- **On contact the guest gets two reads.** First a read with status 18,
  holding the partner's last XID. Then a read with status 16, SNRM
  received. SSP checks the XID against the remote system's
  block ID and XID before it accepts the contact.
  - Every System/36 sends block 03E. A remote System/36 must be configured
    with that block ID.

### Buffers in a storage block's work area

A write whose request has `+5` bit 40 set does not name a guest address at
`+13..15`. That field is a byte offset into the task work area of the
storage block at `+56..58`, counted from the block's page `+12`
(the SNA communications I/O action's constructor). SSP's APPC data manager sends this
way.

## Which releases can use a line

SVC 44 comes in two forms, chosen by the machine model:

- **The Advanced/36 form** (`advanced36`, SSP 7.5): SSP hands the IOP
  parameter lists (`PL`) and request blocks with an operation at `+38`, and
  the line model plays the 2609 port and its SDLC firmware.
- **The MLCA form** (`5360`, `5360-s3`, `5362`: the 8-inch releases `r3`,
  `r4` and `r5` in `autoinstall`, and the 8-inch R5 M1 by hand; `5363`, `5364`:
  SSP 5.1, `r5.1` in `autoinstall`): SSP's own line modules (`#SDIT`,
  `#SDLC`, `#SDRI`) drive the multiline communications adapter.  SSP 5.1 for
  the 5363/5364 carries the same line modules as R5.1 (they differ only in
  the SVC opcode) and issues the same requests; its adapter is a card the
  console PC or I/O processor runs, which a model of SVC 44 does not see.  Each
  request is an `IS` block carrying an adapter command (`80C0` enable, `8300`
  and `8700` receive, `82`-`86` transmit, `88`/`8F` autoresponse, `8080`
  disable) and the line in byte `+18`; SSP builds every SDLC frame itself.

On R3, R5, R5.1 and 5.1, `ENABLE` of an APPC subsystem opens the line: `show comm` shows
`line1: MLCA, open, enabled, secondary station 01, 9 receive IOBs held`,
`STATUS SUBSYS` shows the subsystem `Enabled`, and `DISABLE` turns the line
off.  Only SDLC is modelled; a BSC, X.21, X.25 or autocall line's enable
ends with a controller check (completion 44).  Over a snusnu link the line
model plays the primary station for the System/36's secondary: the
partner's XID reaches `#SDLC` as an XID command, the guest's answer goes to
the partner, the partner's link ready arrives as SNRM, and once the guest
answers UA its I-frames and the partner's PIUs pass both ways.

A primary System/36 (`+7` = 03, the role `autoinstall r5.1` configures for
`SNUSNU.PING`) works over a link too.  SSP's `#SDLC` sends nothing while
MLCA autopoll (`8800`) runs: it queues each XID, SNRM and I-frame on its
station's entry in a poll list in main storage and waits for the adapter to
end autopoll.  The line model walks that list as the MLCA does: a station
with a transmit queued ends autopoll (the `8800` IOB is posted with the
station at `+0C`), a station in normal response mode is polled with RR and
stays polled while it answers the RR expected, any other answer is posted
in the next receive IOB and ends autopoll, and a station not yet contacted
is slow polled with TEST.  The station at the far end of the line is the
link's own: it takes XID and TEST to the partner and back, answers SNRM
with UA once the circuit is open, answers polls with the partner's PIUs as
I-frames (or RR), and asks to be disconnected (RD) when the partner ends
the call.  `ENABLE APPCSUBS,#CNFGLIB,1` then `STRTGRP PING` starts the
session group: `STATUS APPC,PING` shows `*BLANK Started` with one active
local session.  With nothing connected a primary's polls go unanswered and
idle detect is posted after 3 seconds.
R4 needs a diskette that is damaged on bitsavers (below).

On R3, CNFIGSSP's storage panel (6.0) accepts 0128 to 1024 K only, so type
1024 over the 5360's default.  The apply then asks, in order, for the OLPD
volume (`5727-SS1, 14`), for `BCPD` (on none of the R3 diskettes: answer 0
again and it goes on), for `COMMBASE` (`5727-SS1/FEAT-6001, 01`, `S36_047`)
and for `CICFMRI` (`5727-SS1, 6`, `S36_036`).

With nothing connected the adapter answers as a nonswitched modem with no
station behind it does:

| Command | Answer |
| --- | --- |
| `80C0` enable, `80D0` reenable | completion 40: DTR and DSR are on |
| `8080` disable | completion 40; queued receives and the autoresponse are dropped without a post (SSP reclaims them) |
| `8300`/`8700` receive (secondary) | held: a nonswitched receive has no inactivity timer |
| `82`, `84`, `85` transmit (secondary) | held: no primary polls the station |
| `82`/`86` transmit (primary) | completion 40; 3 s later the next receive is posted 41 with status 01 (idle) |
| `88` start autoresponse (secondary) | held |
| `88`/`89` start autopoll (primary) | the poll list is walked every pass (131 ms): a queued transmit ends it (40, station at `+0C`); a station in normal response mode is polled and, unanswered, idle detect is posted in the next receive and then the start |
| `8F` stop | completion 40, then the start it stops (a primary's stop with autopoll off: completion 40 alone) |
| `8E` DSR wait | completion 40 |
| a line the machine lacks, a line not enabled, another protocol | completion 44 (controller check) |

### Installing communications on an 8-inch release

`autoinstall r5` and `autoinstall r5.1` install the communications
features (`r5.1` from the 5.25-inch 5.1 set, feature 6047); `r5.1` also writes the line member `APPCLINE` and the APPC
subsystem `APPCSUBS` for snusnu ("Communications for snusnu" in
[autoinstall.md](autoinstall.md) has the steps after the installation).  By
hand, the features are on separate program-product diskettes in the same
bitsavers sets:

| Release | Base and extended communications (5727-SS1/FEAT-6001) | Online problem determination (5727-SS1 volume holding `PD3.COMM`) |
| --- | --- | --- |
| R3 | `S36_047` (one volume: `COMMBASE`, `COMMICF`); `CICFMRI` from `S36_036` (5727-SS1 volume 6) | `S36_021` or `S36_044` (volume 14) |
| R4 | `S36_102` or `S36_107` (volume 1), `S36_103` or `S36_108` (volume 2) | `S36_121` (volume 13); the copy on bitsavers is damaged (tracks 60-76 unreadable) and CNFIGSSP stops on `#ONLPD` with SYS-2520 |
| R5 | `S36_190` or `S36_200` (volume 1), `S36_191` or `S36_201` (volume 2) | `S36_171` or `S36_216` (volume 14) |
| R5.1 | `S36_006` or `S36_240` (volume 1), `S36_007` or `S36_241` (volume 2) | `S36_154` or `S36_252` (volume 11) |

No set on bitsavers holds the SSP-ICF feature diskette (5727-SS1/FEAT-6266,
file `ICFBASE`).  Without it, CNFIGSSP must not add "Base SSP-ICF"; the
apply would wait for that diskette.  APPC configuration does not need it.

CNFIGSSP installs them (see [installing-ssp-5.1.md](installing-ssp-5.1.md)
for the same flow on 5.1).  Attach each diskette writable
(`attach diskette0 <image> rw`) when SSP asks for it:

1. `CNFIGSSP`, option 2 (create or change member `SYSCNFIG`, based on the
   master configuration record), then option 2 for the program products.
2. On panel 21.1 (Feature 6001, communications), type `+` for "Base
   communications support" and "Extended communications support".  CNFIGSSP
   adds "Online problem determination for communications" by itself.
   Extended communications is what makes CNFIGICF and APPC available.
3. Option 5 saves the member; option 12 applies it, area 2 (additional
   programming support).  SSP asks for the OLPD volume, then FEAT-6001
   volumes 1 and 2.  Answer N to the printout and PTF questions; at
   "System configuration complete" the machine stops.  IPL it from disk.

After that, CNFIGICF defines an SNA/SDLC line member (nonswitched,
station address 01) and an APPC subsystem member, and `STATUS COMM` shows
line 1.  `ENABLE` opens the line as above; `trace comm` shows each adapter
command and its completion.  The `mlca_enable` gate checks this on such a
volume (`SIM36_MLCA_VOLUME`).

On SSP 5.1 (`r5.1`, a `5364`), `autoinstall` already installs base and
extended communications (feature 6047).  The line is not configured there
until `SETCOMM 1,NONSWTCH,NOCLOCK` and an IPL (`ENABLE` otherwise answers
SYS-7914 "Line is not configured on the system"); CNFIGICF is then the
same.  The `mlca_enable_5364` gate checks such a volume
(`SIM36_MLCA_5364_VOLUME`).

## A lost connection

A leased SDLC line can lose its modem or its circuit at any time.  Neither
end receives a DISC or an RD: the primary's polls go unanswered and the
secondary is not polled any more.  The primary gives up after its retries,
the secondary after its inactivity timer, and both report the line
inoperative to the system, which asks the operator whether to retry.  A
lost snusnu connection (a concentrator restart, a network outage, a timed
out WebSocket) and a circuit the concentrator resets because a link on the
way went (reset reasons local link, remote link and route gone) are treated
the same way.  A partner that ends the call (a circuit close, or any other
reset) is still a disconnect: DISC to a secondary, RD to a primary (see
[A partner that hangs up](#a-partner-that-hangs-up)).

On the `advanced36` model:

- The station hears nothing more.  PIUs the guest writes are taken and never
  acknowledged.
- A primary station is inoperative 24 seconds later (the IOP's 8 tries at
  3 seconds); a secondary 30 seconds later (its inactivity timer).  Its read
  completes with status 81 and `+18` = FF, line inoperative, and pending
  writes end with 81.  SSP 7.5 answers with `SYS-8457` "Connection failure"
  on the system console, options 0 (retry) and 2 (cancel), and keeps the
  line allocated and the SSP-ICF subsystem enabled.  It no longer ends the
  line and disables the subsystem (`SYS-5649 No SSP-ICF subsystems
  enabled`).
- If a new call arrives before the timer (the link came back and the
  partner called again), the old station is inoperative at once: the new
  call is a new station activation.
- Answering 0 makes SSP enable the line again.  A primary then sends its
  XID, which places the call to `snusnu-partner`; a secondary waits for the
  partner's call.  Answer the secondary's message first, so that it is
  ready for the call.  Sessions do not survive: start the session group
  again (`STRTGRP`), or let the application's own retry start new ones.
- While the link is not connected, an XID or TEST the guest sends goes
  nowhere and is retried every 3 seconds, like the IOP's retries, so the
  call is placed as soon as the link comes back.  If the retries run out
  first, the XID completes with status 81 (line inoperative) instead of 21,
  and SSP shows `SYS-8457` again.  This is also what happens when the
  concentrator is unreachable at `ENABLE`: the subsystem stays enabled, and
  the operator retries once the link is up.  An XID that runs out while the
  link is up (no route to the partner, or the partner not answering) still
  completes with 21.

On the 5360 and 5362 (MLCA) models the line model plays the other end's
station and simply falls silent.  For a secondary guest it stops polling and
sends no DISC, so the guest's own inactivity timer ends the session; the
next call contacts it again with SNRM.  For a primary guest its polls meet
idle detect, never RD, and the guest's error recovery reports the line.

The microcode 5362 is described [below](#the-microcode-5362).

The research behind this, with the A/36 host code it follows, is in
`docs/s36/comms/snusnu-redial-line-failure-2026-12-19.md` in the research
notes.

## A partner that hangs up

A partner may end the call on purpose.  OS/400 does so on a switched or LAN
connection when the last session on it ends (`SWTDSC(*YES)`), and it still
accepts the next call.  The concentrator passes that on as a circuit close,
and the line model gives the guest what the Advanced/36's line code gives
it for a received RD or DISC:

- A primary gets RD received (14).  Its station waits for the guest's
  disconnect: writes are rejected (41), the disconnect is good at once
  (10), and the station is then free, so the next open station is good
  (10), not "station in use" (23).  SSP 7.5 then opens the station and
  sends its XID at once: it calls the partner back.  If the partner
  answers, the station is contacted again and the line and the SSP-ICF
  subsystem stay as they were; start the session group again when it is
  needed.  If nobody answers, the XID ends with 21 after the IOP's retries
  and SSP ends the line, as on a leased line whose partner is down.
- A secondary gets DISC received (15); its pending writes end with 41 and
  its station is inactive until the next enable (a disconnect on it is 41).
  SSP 7.5 then ends the line, as it does on real hardware.
- A primary's own disconnect frees the station the same way, so open
  station after it is good.

Before, the disconnect after RD was answered 42 and the open station 23, and
SSP ended the line and the subsystem (`SYS-5649`) even though the partner
would have taken the call.  The `snusnu_partner_close` gate checks the
primary's path against a scripted partner (`sim36_snusnu_partner`) that
hangs up and answers the next call.

The station tables this follows are decoded in
`docs/s36/comms/snusnu-partner-close-2026-12-20.md` in the research notes.

## The microcode 5362

With `set machine csp-type microcode` a 5362 has a line only when its
communications line card is fitted, and that card has line 1 alone:

```
set machine csp-attachments slca-e
set line1 snusnu-token env:SNUSNU_TOKEN
set line1 snusnu-cp SIM36
```

Install SSP with the card fitted; that is what was tested.  Settings for other lines are kept but have no effect.

- Whether the System/36 is the primary or the secondary station comes from
  its line member; SIM/36 finds out from what SSP does.
- While SSP has the line open (`ENABLE` to `DISABLE`) the machine runs in
  real time, because the partner does.  While the link is down or refused,
  and without a snusnu setting, it runs at its own speed.
- Loading a snapshot taken with the line open ends the call.  Set the
  `line1` settings before `load snapshot`.
- After that, or after a lost link, a primary waits for the operator:
  within half a minute `SYS-8450` "Connection failure" is on the system
  console, and option 0 calls the partner again.  `DISABLE` and `ENABLE`
  work too.  A secondary takes the next call by itself.  Start the session
  group again.

[hardware-csp.md](hardware-csp.md), section 18.12, describes the card.

## Messages and tracing

The console always shows, once per change of state:

- `line<n>: SDLC line opened by the system (2609 CMNnn), nothing connected`
  (or `carried by line<n> snusnu`), when SSP opens the line;
- `line<n>: link up (...)` and `line<n>: link down: <why>; reconnecting`;
- `line<n>: link refused: <why>` for a rejected token, a failed certificate
  check (with the TLS library's message) or an administrative close;
- `line<n>: call connected to <partner>` and `line<n>: call ended`;
- `line<n>: call lost: <why>; the station hears nothing more` when the link
  drops under a call (see [A lost connection](#a-lost-connection)).

A state that repeats (a reconnect loop) is not printed again; at most once
a minute a line says how many times it recurred.  `show comm` shows each line's
state, its read blocks, retained requests and link counters.

Four trace classes go deeper (`trace <class>`; see RUNNING.md section 7):

| Class | Shows |
| --- | --- |
| `comm` (alias `svc44`) | each SVC 44 block decoded (eyecatcher, operation, line, station, status), each completion with the reason, read blocks posted to the owning task |
| `comm-data` | adds hex dumps of PIUs, XIDs, TEST data and the line-open data block; turns on `comm` |
| `snusnu` | the link: connecting, welcome, route snapshots, circuits, timeouts, close codes, and the link's events as the line model takes them |
| `snusnu-frames` | adds one line per WebSocket message by type and size (`<- welcome, 213 bytes`); turns on `snusnu` |

No message or trace class prints the token or the `Authorization` header;
anything a server echoes back is scrubbed before it is logged.

## Testing a link

`sim36_snusnu_probe` (built with the tests) plays the System/36's part:
it connects, calls a partner as the primary station, exchanges XID3s,
activates the link and runs one APING conversation with the
concentrator's `SNUSNU.PING` service:

```
sim36_snusnu_probe --token file:$HOME/.config/snusnu/token --cp S36
```

Without `--url` it uses the public concentrator.  A `--cp` without a NETID
is placed in the NETID the concentrator assigns to the token, learned from
a first short connection.

Two options measure the link itself.  `--test-echoes N` times N TEST round
trips (the service echoes TEST commands before link ready) and prints the
link's added latency each way: from the call to the frame leaving, and from a
frame arriving to the doorbell.  `--idle-seconds N` idles past the read
deadline and, on Linux, reports how often the network thread woke.

The link's network thread is event-driven.  It sleeps in `curl_multi_poll` on
the WebSocket until a frame arrives, the next timer is due (the 5-second
Ping, the 15-second read deadline, the welcome deadline, or a deferred
circuit open), or the emulator wakes it with `curl_multi_wakeup` because it
queued a frame or credit or stopped the line.  An idle link wakes about once
every two seconds (Pings and Pongs), and a frame the guest sends goes out
within tens of microseconds.  What arrives rings the machine's doorbell; the
emulator takes it at its next preemption point, or at once when idle.

`test/snusnu-qa.sh` (ctest `snusnu_qa`) builds the snusnu QA concentrator
from a snusnu checkout (`SNUSNU_DIR`, default `../snusnu`), or takes one
already built from `SNUSNU_QA_CONCENTRATOR`, runs it on `127.0.0.1` at a free
port (`SNUSNU_QA_PORT` fixes one) and runs the probe against it with the
published QA fixture token.  It is skipped without a QA concentrator (no
prebuilt one, and no Go or checkout to build it).

`test/snusnu-s36-pair.sh` (ctest `snusnu_s36_pair`) runs two System/36
guests from `SIM36_COMMS_VOLUME` against a QA concentrator (built from
`SNUSNU_DIR`, or taken from `SNUSNU_QA_CONCENTRATOR`) on `127.0.0.1` at a free
port (`SNUSNU_QA_PORT` fixes one).  Like `snusnu_qa`, it waits for the
concentrator's "QA accounts" log line before it looks at the port, and makes
sure the server listening there is its own (`test/snusnu-qa-listen.sh`).
- It reconfigures one guest as the primary with CNFIGICF.
- It enables both guests, and starts the APPC session group from the
  primary.
- It checks that the following cross the concentrator:
  - the SNASVCMG BIND and its response;
  - CNOS;
  - the user sessions.
- It is skipped without Go, the checkout or the volume.

`test/snusnu-redial.py` (ctest `snusnu_redial`) sets up the same pair and
takes their concentrator away (see [A lost connection](#a-lost-connection)).
- The primary enables with the concentrator down, gets `SYS-8457`, and
  recovers through option 0 once it is up.
- The concentrator is killed under a started session group and restarted.
- A long outage, with an operator retry while it is still down.
- After each one, both subsystems are still enabled, and the group is
  started again with an active session.
- It is skipped without the volume or a QA concentrator.  It never prints a
  guest screen; on failure it shows only SIM/36's own trace lines.

`test/snusnu-partner-close.py` (ctest `snusnu_partner_close`) sets up the
pair's primary alone and calls `sim36_snusnu_partner`, a scripted secondary
on the same QA concentrator (see [A partner that hangs up](#a-partner-that-hangs-up)).
- The partner hangs up twice.  Each time the guest gets RD, its disconnect
  and open station are good, its XID calls the partner back, the station is
  contacted again, the line is never detached and the subsystem stays
  enabled.
- The partner hangs up and stops answering: the XID ends with 21 and SSP
  ends the line.
- It skips like `snusnu_redial`, and prints only PASS and FAIL lines.
