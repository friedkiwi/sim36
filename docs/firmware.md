# IPL ROS files for a hardware control storage processor

SIM/36 has two control storage processors (CSPs). The default one is native
code: it runs no IBM microcode and needs none of the files on this page. The
*hardware* CSP, `set machine csp-type microcode`, runs the real CSP microcode;
it supports the 5362 (`set machine model 5362`). Its first program is the
**IPL ROS**, the read-only storage each System/36 system unit starts from at
power-on. The ROS runs the basic assurance test, finds the disk or diskette
attachment and reads the first disk sectors, which load the rest of the
microcode.

SIM/36 ships no IBM code. You supply the ROS file, or SIM/36 downloads it
from [bitsavers](https://bitsavers.org) when you ask it to. This page says
which file each model needs, where SIM/36 looks for it, and what it does
when the file is not there.

## The files

| Model | File | Size | What the CSP loads |
|---|---|---|---|
| 5362 | `8264791.bin` | 8 192 bytes | the whole file, at control storage 0000-0FFF |
| 5363 | `92X7338.bin` | 32 768 bytes | bytes 2000-3FFF only, at control storage 0000-0FFF |
| 5364 | `S36ROS.CSP` | 10 240 bytes | the whole file, at control storage 0000-13FF |

- **5362**: `8264791.bin` is the ROM of the control panel card.
- **5363**: `92X7338.bin` is the 32 KiB system ROM. Its low 8 KiB (bytes
  0000-1FFF) are the control panel processor's own program, not CSP code.
  The CSP half, bytes 2000-3FFF, holds the same IPL program as the 5364's
  `S36ROS.CSP` except the disk-loader end.
- **5364**: the PC writes `S36ROS.CSP` into control storage at power-on. It
  is a file on the PC-DOS support diskette *PC CODE 01*.

**The 5362 panel program (optional).** Beside the ROS, the 5362's
control-panel card has an EPROM of its own for its microcontroller, an 8031:

| Item | File | Size | What uses it |
|---|---|---|---|
| `5362-panel` | `2462239.bin` | 8 192 bytes | the panel card's processor, which SIM/36 emulates (an 8051 core, docs/hardware-csp.md §18.10); not loaded into control storage |

With the file, the 5362's panel is the real one: its program runs the
self test, the IPL and every panel function, and answers the CSP's panel
requests. Without it, SIM/36 models the panel's functions itself (§18.9), and
everything else works the same. `set firmware 5362-panel none` leaves the
file out even when it is there. The test scripts use the card only when
`SIM36_FIRMWARE_5362_PANEL` names the file, so a file in the current folder
never changes a test run.

Control storage holds 16-bit words, stored big-endian: byte 2n of the file
is the high half of word n.

The folder always holds the **whole** file under its own name: all of
`92X7338.bin`, and `S36ROS.CSP` as it is on the diskette. SIM/36 picks out
the part it needs when it loads it. So you can put your own copy there and
never use the downloader or the extractor, for example if bitsavers is not
reachable.

### Where bitsavers has them

| Model | URL | SHA-256 |
|---|---|---|
| 5362 | `https://www.bitsavers.org/bits/IBM/System_36/firmware/5362_ctl_panel_slot_F_8264792/8264791.bin` | `35911a18baabbf1ec90ea3afa4613a29493237ae8ae61756cf3ca4469764d5c3` |
| 5362-panel | `https://www.bitsavers.org/bits/IBM/System_36/firmware/5362_ctl_panel_slot_F_8264792/2462239.bin` | `3b480f662b4e786dbddceac57e5852aed096fe13cd0e00da0132e2712fb5a654` |
| 5363 | `https://www.bitsavers.org/pdf/ibm/system36/5363/firmware/92X7338.bin` | `1646a26218c1c44a97a1204ed59f5fe14e17745c5fae06964672fc020f573f4a` |
| 5364 | `https://www.bitsavers.org/bits/IBM/System_36/5363/S36-5.25.zip` (10 278 755 bytes) | zip `cd78333bc930c5fb1f8d3b2273a9733d725fd38809d3172adf2d90a52d14c8e5` |

For the 5364, the file comes out of the archive in three steps:

1. the ZIP holds `S36-5.25/PCCODE1.IMD`, an ImageDisk capture of the 360 KB
   PC-DOS 3.2 diskette (40 cylinders, 2 heads, 9 sectors of 512 bytes);
2. the capture becomes a flat diskette image;
3. the image's FAT12 root directory has `S36ROS.CSP`, SHA-256
   `37d8b58e008ff56c58148003c3f0894811414cdb8c68745ac626b38d57f0d9f2`.

This archive is the one `autoinstall r5.1` downloads. When the autoinstall
media cache already holds it, `fetch firmware 5364` uses that copy and needs
no network.

## Where SIM/36 looks

When the hardware CSP needs its ROS, SIM/36 looks in this order:

1. **The path configured for the model**, with `set firmware <model>
   <path>`. When a path is configured, SIM/36 looks only there. If the file
   is not there, that is an error: SIM/36 does not fall back to another
   file.
2. **The current folder**, under the file's own name (`8264791.bin`,
   `92X7338.bin`, `S36ROS.CSP`).
3. **Otherwise it asks** whether to download the file from bitsavers into
   the current folder. Once the file is there, it is found by step 2 from
   then on.

The file is checked when it is found:

- The **size** must be the one in the table. A file of another size cannot
  hold the ROS at the right offset, so SIM/36 refuses it and says so.
- If the **SHA-256** differs from the bitsavers copy's, SIM/36 still uses the
  file and notes the difference in `show firmware`. You may hold another
  revision of the ROM or a dump of your own machine. If the copy is damaged,
  the CSP's own self-test will show it.
- What `fetch firmware` and `extract firmware` write must be the bitsavers
  file, with the pinned hash. Anything else is refused, and nothing is
  written. They never overwrite a file that is already in the folder under
  that name.

`autoinstall` of a release whose id ends in `-csp` needs the 5362 ROS too. It
uses the file found by step 1 or 2. When there is none it downloads the ROS
with the rest of the media, because asking for the installation is the
request, and configures its path with `set firmware 5362`. A configured path
that holds no usable file is an error, as above.

## Offline, and never asked from a script

The base emulator does not need bitsavers or the internet. Only two things
touch the network for it: `fetch firmware`, and a yes to the download
question. (`autoinstall` downloads too, unless you add `--offline`.)

From a command file (`-s`, `do`), from a startup file or from piped input,
SIM/36 never asks the question. A missing ROS is an error that names the
file, its size, the folder to put it in, the bitsavers URL and the commands
below. Only an explicit `fetch firmware <model>`, or `--yes`, downloads it.

## Commands

```text
show firmware [<model>]
fetch firmware <model>|all [--offline]
extract firmware <model> <file>
load firmware <model> [--yes]
set firmware <model> <path>|default
```

| Command | Effect |
|---|---|
| `show firmware` | For each model: the file, the byte range and its control-storage address, where the file was found, and whether its SHA-256 is the bitsavers copy's. |
| `fetch firmware <model>` | Downloads the file, or the archive that holds it, from bitsavers into the autoinstall media cache (https only, a partial download is continued, and the size and SHA-256 are checked). Then it writes the whole ROS file into the current folder. `all` fetches every model's file. `--offline` uses only what the cache already holds. |
| `extract firmware <model> <file>` | Does the same from a copy you hold: the ROS file itself, the bitsavers ZIP, the diskette as `.IMD`, or a flat diskette image. |
| `load firmware <model>` | Takes the power-on path of a hardware CSP: it finds the file and loads the words, and reports what it loaded. If the file is missing, it asks at the interactive prompt; from a script it fails unless `--yes` is given. |
| `set firmware <model> <path>` | Configures the file's path; `default` goes back to the current folder. `save config` keeps the setting. In a legacy INI file, the setting is `[machine] csp_ros_<model> = <path>`. |

Every `<model>` above also takes the item `5362-panel`, the panel program.
`show firmware 5362` lists both 5362 files. `set firmware 5362-panel none`
leaves the panel program out (only an optional file takes `none`).

The downloads use the same machinery and certificate rules as
[autoinstall](autoinstall.md): libcurl with the host's own certificate trust,
and a generic `SIM36/<version>` user agent.

## Keep these files out of the repository

The ROS files are IBM code. They are never committed to SIM/36. A checkpoint
of a machine with the hardware CSP holds its control storage, IBM's microcode
included, so do not share one. SIM/36's own tests use synthetic ROMs, ZIPs
and diskettes built by the test.
`test/firmware-local.sh` checks the extraction against real copies, but only
when `SIM36_FIRMWARE_MEDIA` names a folder holding them. It is a `media` test
and is not part of the default CI run.
