# Communications lines over snusnu

SIM/36 can attach an emulated System/36 communications line to a
[snusnu](https://github.com/friedkiwi/snusnu) concentrator, the hosted SNA
network.  The emulator connects to the concentrator as a small router with one
station, the System/36, and carries its SDLC traffic (XIDs, link activation,
PIUs and disconnects) as snusnu circuits.  The emulated line finishes the SDLC
sequencing, polling and retransmission itself; only whole PIUs cross the
network.

This release provides the host side of the link: the connection, the snusnu
router protocol and the monitor configuration.  The guest side (the SDLC line
model behind SVC 44) is not wired yet, so a configured line does not start a
connection by itself.  `sim36_snusnu_probe` exercises a link without a guest;
see "Testing a link" below.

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
`set line<n>` commands.  A snapshot keeps the lines but not their snusnu
settings: a loaded snapshot's lines take this session's settings for the same
line numbers.

### The router token

The token is the router credential from the concentrator's router page.
The public concentrator requires one; a line with its own URL and no token
connects without an `Authorization` header.  The token grants the router's
NETID on the network, so SIM/36 never shows or stores it:

- `show config` prints only where it comes from (`env:SNUSNU_TOKEN`,
  `file:/path`, or "entered, not shown");
- `save config` saves an `env:` or `file:` source, never a typed token (a
  comment marks that one was entered);
- snapshots do not carry communications-line settings at all, and loading
  a snapshot keeps the session's own lines;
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

`test/snusnu-qa.sh` (ctest `snusnu_qa`) builds the snusnu QA concentrator
from a snusnu checkout (`SNUSNU_DIR`, default `../snusnu`), runs it on
`127.0.0.1:18081` and runs the probe against it with the published QA
fixture token.  It is skipped without Go or the checkout.
