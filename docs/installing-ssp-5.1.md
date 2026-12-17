# Install SSP 5.1

This guide creates and boots a new SSP 5.1 fixed-disk image by hand, from
the 5.25-inch diskettes on a 5364. Start in the root of a SIM/36 checkout
with SIM/36 and a `tn5250` client ready to run.

For a complete SSP 5.1 system, use `autoinstall r5.1` (also `autoinstall
51`) instead: it installs the 8-inch SSP 5.1 on a 5360 with every licensed
program bitsavers has for 5.1 from both sets, and the communications
members for snusnu. See [autoinstall.md](autoinstall.md).

## 1. Download and unpack the archive

Download [S36-5.25.zip](https://www.bitsavers.org/bits/IBM/System_36/5363/S36-5.25.zip)
and extract it under `work/ssp51`. The commands below expect to find
the `SSP51-*.IMD` files under
`work/ssp51/S36-5.25/SSP-5.1`.

## 2. Convert the diskettes

SIM/36 attaches flat sector data rather than ImageDisk containers:

```sh
python3 tools/imd2flat.py -o work/ssp51/flat \
  work/ssp51/S36-5.25/SSP-5.1/SSP51-{01,02,05,06,07}.IMD
```

These are the base SSP volumes requested by generation. Volumes 03 and 04
continue the optional `HELPMRI` data set, volumes 08 through 11 contain
optional products, and `MCODE12` holds physical 5364 microcode, which the
virtual Advanced/36 does not use.

The converter prints a `deleted-data mark` warning for each sector of the
label track (cylinder 0) of every SSP volume. That is expected: those sectors
are converted as data, which is what SIM/36 reads.

## 3. Start SIM/36 and create a blank fixed disk

Start SIM/36 and leave its monitor running:

```text
sim36
```

At the `sim36>` prompt, select the 5364 machine model and create the fixed
disk. `create disk0` writes a blank 200 MB image (819200 256-byte sectors)
and attaches it as `disk0`; add `--yes` to replace an existing file:

```text
set machine model 5364
create disk0 work/ssp51-new.img 200M
```

## 4. Restore the base SSP volumes

Configure the attended diskette reload and its installation media:

```text
set machine ipl-source diskette
set machine ipl-type attend
attach diskette0 work/ssp51/flat/SSP51-01.img ro
```

In another terminal, connect a 5250 client to the multiplexer:

```sh
tn5250 telnet://127.0.0.1:2300
```

On the station-selection panel, enter `0.0` and press Enter. This should be pre-filled
on the first connection. Then start the installation from the SIM/36 monitor:

```text
ipl
```

W1 displays `SSP GENERATION AND RELOAD - SIGN ON`. The user ID, password
and answers are filled in, and the panel shows
`SYS-3908 System error--an invalid SSP was found`. (The 5.1 media checks
that the machine identifies itself as a 5363 or 5364; on any other identity
it stops at once with `SYS-0239 Invalid SSP`, which is why the model is set
first.) Change
`Load functional microcode?` to `N` and press Enter. The answer `N` skips the
microcode diskette; to load the microcode instead, see
[Loading the functional microcode instead](#loading-the-functional-microcode-instead).

The `MESSAGES` panel shows `SYS-3908` again. Press Enter to reveal the more
specific `SYS-3922 SSP level error. SSP = 05, Microcode = 00`, then press
Enter again. These are diagnostics for the initially empty system area, not a
terminal failure.

![The initial SYS-3908 and SYS-3922 diagnostics](images/ssp51/initial-diagnostics.png)

The reload initializes the system files, processes volume 1, and asks for
volume 2:

![SSP requesting SSPMRI volume 02](images/ssp51/request-volume-02.png)

When SSP requests the next `SSPMRI` volume, replace the diskette from the
SIM/36 monitor:

```text
diskette insert work/ssp51/flat/SSP51-02.img
```

Press Enter on W1 and wait for the next media request. The base installation
then requests `SSPBASE`, which starts on volume 05; volumes 03 and 04 are not
needed. Insert volumes 05, 06, and 07 in the same way as SSP requests them.

## 5. Finish generation

After volume 07, the `SSP GENERATION AND RELOAD - MESSAGES` panel shows:

```text
IPL initialization in process - please standby.
SSP reload complete, remove diskettes.
Microcode load complete, remove diskette.
```

Generation is then finished. SSP stops the machine by itself to request the
IPL from disk; `show status` at the SIM/36 monitor reports `machine stopped`.
IPL the generated fixed disk from the monitor:

```text
diskette eject
reset --yes
set machine ipl-source disk
set diskette0 writable
ipl
```

The 5250 client stays connected to W1 across the reset, and W1 shows the
SSP 5.1 `IPL SIGN ON` screen. `set diskette0 writable` takes effect at this
IPL. It is only needed to install licensed programs (section 7), because SSP
writes to every diskette it reads there.

## 6. Sign on

A new system has no password security, so any user ID signs on. Type a user
ID such as `OPER`, a date as `MMDDYY` and the time as `hhmmss`, then press
Enter. SSP 5.1 reads two-digit years as 19xx and its own date is `031687`, so
pick a date after that and before 2000, such as `121687`. If SSP answers
`SYS-5518 Earlier date entered` (for a year after 1999) or
`SYS-5519 Date not changed`, press Enter to accept the date anyway.

W1 shows the `MAIN` help menu. Type `CATALOG` on the command line and press
Enter to list the volume table of contents on the printer, station `0.1`.

## 7. Install the utilities and RPG II

SSP installs licensed programs through `CNFIGSSP`. You add the programs to a
configuration member, then apply that member to the master configuration.
SSP then asks for each diskette it needs. This section installs the
utilities (DFU, WSU, SEU and its source formats, SDA) and RPG II.

Convert the diskettes SSP asks for. Two of the captures contain sectors that
ImageDisk could not read. Neither sector belongs to a file, so convert those
two with `--allow-bad`, which fills the unreadable sectors with zeros:

```sh
python3 tools/imd2flat.py -o work/ssp51/flat \
  work/ssp51/S36-5.25/S36UTIL1.IMD work/ssp51/S36-5.25/S36UTIL2.IMD
python3 tools/imd2flat.py --allow-bad -o work/ssp51/flat \
  work/ssp51/S36-5.25/SSP-5.1/SSP51-11.IMD work/ssp51/S36-5.25/S36RPGII.IMD
```

The converter should report exactly these unreadable sectors:

- `0/0/3` on `SSP51-11`. This is label record 3, which SSP overwrites at the
  start of every diskette job.
- `48/1/7` and `49/1/7` on `S36RPGII`. The last file on that diskette ends at
  cylinder 34.

If it reports any other sector, the capture is damaged.

On the `MAIN` menu, type `CNFIGSSP` and press Enter. Then follow these
steps:

1. Select option `2`, "Create, change, or delete a configuration member".
   Press Enter to accept member `SYSCNFIG` in library `#CNFGLIB`.
2. Select option `2` to base the new member on the master configuration
   record.
3. The `CONFIGURATION MEMBER DESCRIPTION` panel proposes `1024` K of main
   storage, the storage of a 5364. Press Enter.
4. On the `CONFIGURATION MEMBER MENU`, select option `2`, "Add or delete
   program products, optional SSP, and features".
5. Type `+` next to every item on panel 19.0 (DFU, WSU, SEU, source formats
   for SEU, SDA) and press Enter. Type `+` next to `RPG II` on panel 19.1
   and press Enter. Press Enter on each remaining panel until the
   configuration member menu returns.
6. Select option `5` to save the member. The CNFIGSSP main menu reports
   `Configuration member has been saved.`
7. Select option `12`, "Apply change to the master configuration record",
   and press Enter to accept `SYSCNFIG`. On `CHANGE MASTER CONFIGURATION`,
   type `2` (additional programming support) and press Enter.

`CONDENSE` runs, then SSP stops with
`SYS-3725 Pause--when ready, enter 0 to continue`. The line above that
message gives the label and volume it wants. Each time, insert the matching
diskette from the monitor, type `0` and press Enter:

| SSP asks for | Insert |
|---|---|
| `#ONLPD`, `5727-SS6, 11` | `work/ssp51/flat/SSP51-11.img` |
| `DFU`, `5727-UT6, 1` | `work/ssp51/flat/S36UTIL1.img` |
| `SEUMRI`, `5727-UT6, 2` | `work/ssp51/flat/S36UTIL2.img` |
| `RPG`, `5727-RG6, 1` | `work/ssp51/flat/S36RPGII.img` |

For example:

```text
diskette insert work/ssp51/flat/S36UTIL1.img
```

`SSP51-11` holds the online problem determination support that the master
configuration includes. SSP reports `DFU`, `SEU`, the SEU source formats,
`WSU`, `SDA` and `RPG` as installed. Answer `N` to "Do you want a printout of
this configuration?" and `N` to "Did you receive a special PTF diskette".
After `System configuration complete`, press Enter. SSP stops the machine to
request an IPL from disk, as at the end of generation. Give the IPL commands
from section 5 again (`diskette eject`, `reset --yes`, `ipl`) and sign on.

`CATALOG` now lists the libraries `#DFULIB`, `#RPGLIB`, `#SDALIB`, `#SEULIB`
and `#WSULIB`.

## 8. Compile and run an RPG II program

Create a library for the program, then start SEU on a new RPG member:

```text
BLDLIBR TESTLIB,40
SEU HELLO,R,,,TESTLIB
```

Type each statement into the statement line and press Enter after each one.
The `H` is in column 6:

```text
     H                                                                    HELLO
     FPRINT   O   F 132 132            PRINTER
     C                     SETON                     LR
     OPRINT   T  1     LR
     O                                    5 'HELLO'
```

Press Cmd7. Select option `1` on the end-of-job menu and press Enter on the
panel that follows. Then compile the program:

```text
RPGC HELLO,TESTLIB
```

The compile listing and the overlay linkage editor map appear on the printer.
The listing has no errors of severity `T`. Run the program by typing two OCL
statements: type the first one on the command line, and the second one on the
`Input-Output` display that follows:

```text
// LOAD HELLO,TESTLIB
// RUN
```

The printer prints `HELLO`.

## 9. Install IDDU

IDDU, the interactive data definition utility, is on SSP volumes 09 and 10.
Its install restores files that are stored on the diskettes in compressed
form (`#USERDCT`, `#IDDUSMP` and `#IDDFLDR`). SIM/36 expands them the way the
machine's diskette data compression (SVC 45) does.

Convert the SSP volumes the install reads:

```sh
python3 tools/imd2flat.py -o work/ssp51/flat \
  work/ssp51/S36-5.25/SSP-5.1/SSP51-04.IMD work/ssp51/S36-5.25/SSP-5.1/SSP51-08.IMD \
  work/ssp51/S36-5.25/SSP-5.1/SSP51-09.IMD work/ssp51/S36-5.25/SSP-5.1/SSP51-10.IMD
```

Run `CNFIGSSP` again and change the member you saved in section 7:

1. Select option `2` and press Enter to accept `SYSCNFIG`. Press Enter on the
   `CONFIGURATION MEMBER DESCRIPTION` panel.
2. On the `CONFIGURATION MEMBER MENU`, select option `2`. Press Enter on each
   panel until panel 20.1 appears. Type `+` next to `IDDU` and next to
   `Online information for IDDU`, then press Enter.
3. Select option `5` to save the member, then option `12` to apply it. On
   `CHANGE MASTER CONFIGURATION`, type `2` and press Enter.

Insert each diskette SSP asks for, type `0` and press Enter:

| SSP asks for | Insert |
|---|---|
| `STUP`, `5727-SS6, 7` | `work/ssp51/flat/SSP51-07.img` |
| `SYS-1485` (end of volume) | `work/ssp51/flat/SSP51-08.img` |
| `IDDULOAD`, `5727-SS6, 9` | `work/ssp51/flat/SSP51-09.img` |
| `STUPMRI`, `5727-SS6, 4` | `work/ssp51/flat/SSP51-04.img` |
| `IDDOMRI`, `5727-SS6, 10` | `work/ssp51/flat/SSP51-10.img` |

After you insert `SSP51-08`, SSP reports `SYS-2176` (diskette drive not
ready) once. Type `1` to retry. SSP reports `IDDU has been installed` and
`IDDU online information has been installed`. Answer `N` to the printout
question, press Enter after `System configuration complete`, and IPL from the
disk as in section 7. After you sign on, type `IDDU` to start the utility.

## Loading the functional microcode instead

If you leave `Load functional microcode?` at `Y`, convert
`work/ssp51/S36-5.25/MCODE12.IMD` as well. After volume 07, SSP asks for the
microcode diskette `DSKT12`; insert it:

```text
diskette insert work/ssp51/flat/MCODE12.img
```

SSP reads the diskette, shows `Microcode load complete, remove diskette.`,
and then stops the machine itself to IPL from the new disk, as it does with
`N` (see [microcode.md](microcode.md)). Continue with the reset:

```text
diskette eject
reset --yes
set machine ipl-source disk
ipl
```
