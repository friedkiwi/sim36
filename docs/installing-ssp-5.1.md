# Install SSP 5.1

This guide creates and boots a new SSP 5.1 fixed-disk image. Start in the
root of a SIM/36 checkout with SIM/36 and a `tn5250` client ready to run.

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
`Load functional microcode?` to `N` and press Enter. The Advanced/36 has no
physical microcode to load, so the answer `N` skips the microcode diskette.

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
ipl
```

The 5250 client stays connected to W1 across the reset, and W1 shows the
SSP 5.1 `IPL SIGN ON` screen.

## 6. Sign on

A new system has no password security, so any user ID signs on. Type a user
ID such as `OPER`, a date as `MMDDYY` and the time as `hhmmss`, then press
Enter. SSP 5.1 reads two-digit years as 19xx and its own date is `031687`, so
pick a date after that and before 2000, such as `121687`. If SSP answers
`SYS-5518 Earlier date entered` (for a year after 1999) or
`SYS-5519 Date not changed`, press Enter to accept the date anyway.

W1 shows the `MAIN` help menu. Type `CATALOG` on the command line and press
Enter to list the volume table of contents on the printer, station `0.1`.

## Loading the functional microcode instead

If you leave `Load functional microcode?` at `Y`, convert
`work/ssp51/S36-5.25/MCODE12.IMD` as well. After volume 07, SSP asks for the
microcode diskette `DSKT12`; insert it:

```text
diskette insert work/ssp51/flat/MCODE12.img
```

SSP then reports eight `SYS-3913 Microcode error` lines, one per Enter, for
the physical 5364 control-storage modules:

![The complete SYS-3913 microcode error list](images/ssp51/microcode-errors.png)

The Advanced/36 control-storage processor provides those services itself and
does not load the physical microcode, so these errors do not prevent the
generated SSP from running. Once all eight are listed the generation is
finished, but SSP keeps the machine running and Enter only repaints the list.
Stop it before the reset:

```text
diskette eject
stop
reset --yes
set machine ipl-source disk
ipl
```
