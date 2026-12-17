# Installing SSP with `autoinstall`

`autoinstall` builds a working System/36 from nothing. It downloads a
release's installation diskettes from bitsavers, checks them, converts them,
and then plays the operator for the whole installation: the attended reload
and generation, the IPL from the new fixed disk, and the first sign-on. You
end at the MAIN menu.

```text
sim36> create disk0 ssp51.img 200M
sim36> autoinstall 51
```

## Where the software comes from

SIM/36 contains no IBM software. When you ask for an installation,
`autoinstall` fetches the media from [bitsavers](https://www.bitsavers.org/bits/IBM/System_36/),
the public archive of historical computer software and documentation. The
download happens on your request, from your machine, and the files stay in
your own cache folder. SIM/36 holds only the addresses of those files, their
SHA-256 fingerprints, and the short texts of the installation panels it
answers.

## The releases

```text
sim36> autoinstall list
id   | title                                                    | status
r1   | System/36 SSP Release 1 (5727-SS1 R1 M0, 8-inch)         | works
...
51   | System/36 SSP 5.1 (5727-SS6 R5 M1, 5.25-inch, 5363/5364) | works
```

The third column says whether the release installs on this build of SIM/36.
`works` means the installation reaches its success check. `blocked:` names
the emulator gap that stops it today, and the pull request or work item that
closes it. `autoinstall` refuses a blocked release. To see how far it gets,
add `--force`: the installation stops where it fails and reports the step.

| id | Release | Media (bitsavers) | Machine model | Install time |
|---|---|---|---|---|
| `r1` | SSP R1 M0 (1983), 8-inch | `System/S36_R01.zip` | `advanced36` | 72 s |
| `r2` | SSP R2 M0 (1984), 8-inch | `System/S36_R02.zip`, `System/DSKT/S36_1013.IMD` | `advanced36` | 84 s |
| `r3` | SSP R3 M0 (1985), 8-inch | `System/S36_R03.zip`, `System/R03M00_Features/S36_MCODE_DISKT24.IMD` | `5360` | 86 s |
| `r4` | SSP R4 M0 (1985), 8-inch | `System/S36_R04.zip` | `5362` | 68 s |
| `r5` | SSP R5 M0 (1986), 8-inch | `System/S36_R05.zip` | `5360` | 68 s |
| `r5.1` | SSP R5 M1 (1987), 8-inch | `System/S36_R05.zip` | `5360` | 69 s |
| `51` | SSP 5.1 (5727-SS6), 5.25-inch | `5363/S36-5.25.zip` | `5364` | 38 s |

Every release installs to its success check on this version; the times are
wall time for the whole run on one Linux host, media already in the cache.
`autoinstall list` on your build is the authority.

The 8-inch releases run as the 5360, 5362 or A/36 they were built for. Their
generation ends at "SSP generation complete, MSIPL from disk required" and
waits for the operator, as SSP does on those models; `autoinstall` waits
for that panel and then IPLs from the disk.  Only on a 5364 does SSP IPL
itself, which is how `51` ends.

`autoinstall` installs the base SSP only.  For the communications features
on the 8-inch releases, and what works on them, see "Which releases can use
a line" in [snusnu-link.md](snusnu-link.md).

## What it needs

- **A fixed disk on disk0.** `autoinstall` installs on the disk you attach.
  Without one it stops and tells you how to make one:
  `create disk0 <file> 200M`. Every release here wants at least 200 MB.
- **Permission to erase it.** If the disk already holds data, or a machine is
  constructed, `autoinstall` asks before it erases the disk or resets the
  machine. In a command file or piped input it cannot ask, so it refuses
  unless you add `--yes`. This is the same rule `create` follows.
- **The stations the release needs.** The default configuration has them.
  The 8-inch releases and 5.1 print to a system printer at station 0.1.
  Release 1 refuses to IPL without one. If you declared your own stations,
  `autoinstall` names any that are missing.

## What it does

1. It downloads each file the release needs. Files are fetched one at a time
   and identify themselves as `SIM36/<version>`, with nothing about you. Each
   file is written as `<name>.part` and renamed into place only after its size
   and SHA-256 match the definition. An interrupted download continues where
   it stopped the next time. A file that does not match its fingerprint is
   discarded, and the installation stops.
2. It reads the ImageDisk (`.IMD`) diskette images out of the ZIP files and
   converts them to SIM/36's flat diskette images. The converter applies the
   same rules as `tools/imd2flat.py`. A diskette with unreadable sectors is
   refused, unless the definition accepts that diskette and says why.
   R1 volume 2 is such a case: the only surviving copy has 21 unreadable
   sectors in its message text.
3. It sets the machine model, `ipl-source diskette` and `ipl-type attend`,
   puts volume 1 in the drive, and IPLs.
4. It drives the console W1 through the release's steps. Whenever SSP asks
   for a diskette (`Insert diskette: 05 of 11`, `Volume ID - DSKT12`), it
   inserts the volume and presses Enter. At the end of the generation SSP
   stops the machine. `autoinstall` then resets, IPLs from the fixed disk,
   signs on, and runs the success check (for example `STATUS USERS`).

Progress lines start with `autoinstall:`. Add `--verbose` to also see every
key and typed field.

When a step fails, `autoinstall` stops. It reports the step, the reason, the
text on W1 and a hint. It stops on any of these:

- a `SYS-nnnn` message the definition does not expect;
- a machine check;
- the machine stopping when it should run;
- a step that runs out of time.

The machine is left as it was, so you can inspect it or `panic`.

What remains afterwards is ordinary configuration: the machine model, disk0
and the stations. `save config` writes those lines and not the
`autoinstall` command.

## The cache

The media are kept in a per-user cache folder:

| Host | Folder |
|---|---|
| Linux | `$XDG_CACHE_HOME/sim36`, else `~/.cache/sim36` |
| macOS | `~/Library/Caches/SIM36` |
| Windows | `%LOCALAPPDATA%\SIM36\cache` |

`set autoinstall cache <dir>` chooses another folder (and `save config`
keeps it); `set autoinstall cache default` goes back. The downloads are in
`downloads/`, the converted diskettes in `media/<release>/`.

To install without the network, put the files in `downloads/` yourself and
add `--offline`. `autoinstall media <release>` lists each file's name,
SHA-256, size and URL. `--download-only` fills the cache and installs
nothing.

## TLS

Downloads use libcurl with the host's own certificate trust: Schannel and
the Windows certificate store, Apple SecTrust on macOS, and the
distribution's CA bundle on Linux. SIM/36 ships no CA bundle, and there is no
option to skip certificate verification.

## Options

```text
autoinstall list
autoinstall media <release>
autoinstall <release> [--yes] [--force] [--offline] [--download-only] [--verbose]
set autoinstall cache <dir>|default
```

| Option | Effect |
|---|---|
| `--yes` | Erase a disk that holds data and reset a constructed machine without asking. |
| `--force` | Try a release whose status is `blocked`. |
| `--offline` | Never download; the cache must already hold the files. |
| `--download-only` | Download and verify the media, and stop. |
| `--verbose` | Report every key, typed field and inserted volume. |

## Adding a release

Each release is one `ReleaseDefinition` in `src/Install/Releases.cpp`. It is
data, not code, and holds:

- the id, title, release and modification;
- the machine model, the minimum disk size, the required stations and,
  where needed, the IPL date;
- the files, each with its URL, SHA-256 and size;
- which ZIP member is which volume;
- the expected `SYS-nnnn` messages and the steps;
- the success check.

The unit tests check every definition. For example, each volume must have a
source, each file a well-formed pin, and each model must exist. CI
(`.github/workflows/autoinstall.yml`) installs every release whose status is
`works`. Changing a definition to `works` adds it to CI.

The test gate `autoinstall_offline` runs a full installation from a local
copy of the media, with `--offline`. Set `SIM36_AUTOINSTALL_MEDIA` to a
folder that holds the bitsavers files, and optionally
`SIM36_AUTOINSTALL_RELEASE` to the release (default `51`).
