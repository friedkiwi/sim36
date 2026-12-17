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
set line1 snusnu-partner NETID.PARTNER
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
| `set line<n> snusnu-cp NETID.CP` | The System/36's control-point name, used until the guest's own XID3 names it. |
| `set line<n> snusnu-partner NETID.NAME` | The station a guest call connects to: a CP or LU name published on the network, or a concentrator service such as `SNUSNU.PING`.  Without one the line only answers incoming calls. |

`show devices` (and `show config`) lists each line with what is connected to
it and, for a snusnu line, its settings; `save config` writes them back as
`set line<n>` commands (and `set line1 none` when the default line was
removed).  `set line<n> snusnu off` keeps the line, with nothing connected.
A snapshot keeps the lines but not their snusnu settings: a loaded
snapshot's lines take this session's settings for the same line numbers.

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
must be set for a guest that starts with a null XID.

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
- A lost connection ends any call in progress (the guest sees a disconnect)
  and the link reconnects by itself, backing off from 1 to 30 seconds.  A
  reconnection is a new session: calls are never resumed.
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
with no station at the other end.  The rules come from the Advanced/36's
own line tasks:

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
blocks, and a lost link inoperates a contacted station (status 81 on a
secondary, 21 on a primary).  A primary's SNRM is answered by the link
itself once a circuit is open, the way a snusnu router answers its own
station's SABME: the station is contacted and the partner is told the link
is ready.  The partner sends nothing back.  Without an open circuit the SNRM
gets 21 after the 24 seconds.

## Which releases can use a line

The line model answers SVC 44 the way the Advanced/36 does, so a line works
on the releases that were built for it: SSP 7.5 on the `advanced36` model.
The 8-inch releases (`r3`, `r4`, `r5`, `r5.1` in `autoinstall`) were built
for the 5360 and 5362, whose communications adapter (the MLCA) takes a
different SVC 44 request.  On R5 and R5.1 the communications features
install and configure, but no line opens yet.  R4 needs a diskette that is
damaged on bitsavers (below); R3 has not been tried.

### Installing communications on an 8-inch release

`autoinstall` installs the base SSP only.  The communications features are
on separate program-product diskettes in the same bitsavers sets:

| Release | Base and extended communications (5727-SS1/FEAT-6001) | Online problem determination (5727-SS1 volume holding `PD3.COMM`) |
| --- | --- | --- |
| R3 | `S36_047` (one volume: `COMMBASE`, `COMMICF`) | `S36_021` or `S36_044` (volume 14) |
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

After that, CNFIGICF defines an SNA/SDLC line member and an APPC subsystem
member, and `STATUS COMM` shows line 1.  `ENABLE` of the subsystem returns
and `STATUS SUBSYS` lists it as `Enabled`, but the line is never opened:
`comm` shows `line1: not open, not enabled`.  On these releases SSP's line
task (`#SDIT`) sends the adapter command itself, an `IS` block with an
MLCA command in bytes 10-11 (`80C0`, enable) and no Advanced/36 operation,
and then waits for an answer the line model does not give.  `trace comm`
shows it as a read block "returned" on a line that "did not build it".

## Messages and tracing

The console always shows, once per change of state:

- `line<n>: SDLC line opened by the system (2609 CMNnn), nothing connected`
  (or `carried by line<n> snusnu`), when SSP opens the line;
- `line<n>: link up (...)` and `line<n>: link down: <why>; reconnecting`;
- `line<n>: link refused: <why>` for a rejected token, a failed certificate
  check (with the TLS library's message) or an administrative close;
- `line<n>: call connected to <partner>` and `line<n>: call ended`.

A state that repeats (a reconnect loop) is not printed again; at most once
a minute a line says how many times it recurred.  `comm` shows each line's
state, its read blocks, retained requests and link counters.

Four trace classes go deeper (`trace <class>`; see RUNNING.md section 7):

| Class | Shows |
| --- | --- |
| `comm` (alias `svc44`) | each SVC 44 block decoded (eyecatcher, operation, line, station, status), each completion with the reason, read blocks posted to the owning task |
| `comm-data` | adds hex dumps of PIUs, XIDs, TEST data and the line-open data block; turns on `comm` |
| `snusnu` | the link: connecting, welcome, route snapshots, circuits, timeouts, close codes, and the link's events as the line model takes them |
| `snusnu-frames` | adds one line per WebSocket message by type and size (`<- welcome, 213 byte(s)`); turns on `snusnu` |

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
from a snusnu checkout (`SNUSNU_DIR`, default `../snusnu`), runs it on
`127.0.0.1:18081` and runs the probe against it with the published QA
fixture token.  It is skipped without Go or the checkout.
