### Changes

- New monitor command `create` makes a blank image and attaches it in one step. `create disk0 <image> <size>` writes a blank fixed disk. Sizes are megabytes with an `M` suffix (M = 1048576 bytes, so `200M` is the 209715200-byte disk the SSP 5.1 guide used to make with `truncate`) or exact byte counts. A size SSP would refuse with SYS-2848, because it is not a whole number of 10-sector blocks, is refused with the nearest usable sizes. `create diskette0 <image> 8|5.25|2D|1 [256|512|1024]` writes a diskette with an initialized label track, which SSP's INIT, SAVE and FROMLIBR can use as it is. If the file exists or the slot holds media, `create` asks before overwriting or detaching. From a command file or a pipe it refuses unless `--yes` is given. `save config` records the result as an `attach` line. `help` lists the command, and tab completion offers the slots, the usual sizes and the diskette types.
- `reset` and `save config` share one confirmation helper with `create`. Their prompts and messages are unchanged.

### Testing

- Doctests cover size parsing, every diskette geometry mounted back through the drive, the exclusive-create and replace paths, the refusal from a command file, attach-after-create, `save config` and completion. The `create_media` gate drives the executable through a command file, a pipe and (POSIX) a terminal. The `create_media_volume` gate IPLs the volume with a created diskette and has SSP's INIT rename it.
