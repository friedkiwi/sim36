### Changes

- New `autoinstall` command. `autoinstall list` shows the SSP releases SIM/36 knows and whether each installs today. `autoinstall <release>` downloads that release's diskettes from bitsavers, checks their SHA-256 fingerprints, converts them, and drives the whole installation to a signed-on MAIN menu on the fixed disk attached as disk0. All seven releases install: R1 to R5.1 on 8-inch diskettes and SSP 5.1 on 5.25-inch, each in about one to one and a half minutes once the media are cached. See docs/autoinstall.md. SIM/36 ships no IBM software: the media are fetched on your request.
- `autoinstall` refuses to run without a fixed disk and suggests `create disk0 <file> 200M`. It asks before erasing a disk that holds data or resetting a machine, and refuses in a command file or piped input unless given `--yes`. `--force` tries a release marked blocked, `--offline` never downloads, `--download-only` only fills the cache, and `--verbose` shows every key it presses.
- Downloaded media are kept in a per-user cache folder (`~/.cache/sim36`, `~/Library/Caches/SIM36` or `%LOCALAPPDATA%\SIM36\cache`); `set autoinstall cache <dir>` chooses another, and `save config` keeps that choice.
- ImageDisk (`.IMD`) diskettes are converted inside SIM/36 by the same rules as `tools/imd2flat.py`, so an installation needs no Python.

### Build

- The emulator links libcurl for the downloads. TLS trust comes from the host (Schannel, Apple SecTrust or the distribution's CA bundle); no CA bundle is shipped.
- A new workflow, `autoinstall`, installs every release whose status is `works` from a cached copy of the bitsavers media. It runs weekly, on demand, and on pull requests that touch the CSP, devices, monitor or installer.

### Testing

- Unit tests for SHA-256 (FIPS 180-4 vectors), the ImageDisk reader on synthetic captures, the ZIP path-traversal guard, the media cache, the release definitions' consistency, and the step engine against a scripted console.
- New gate `autoinstall_offline`: a complete installation from a local copy of the media with downloads off. It runs when `SIM36_AUTOINSTALL_MEDIA` names a folder holding the files, and is skipped otherwise.
