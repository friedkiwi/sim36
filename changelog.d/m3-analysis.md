### Features
- Media inspection for the microcode side: `diskette vtoc`, `diskette files`,
  `diskette map` (deleted-data marks, unreadable capture sectors and the
  records changed in memory on a write-enabled ImageDisk capture), `diskette
  modules [name|id]` and `diskette extract` for a microcode diskette's module
  directory, `lib cs [id]` for the fixed disk's control storage library, and
  `dis cs module <name|id>` to disassemble a module straight from the media.
  Before IPL these, and `vtoc`, `lib`, `sector`, `tape vtoc|files`, read the
  attached images read-only without constructing a machine. See
  docs/microcode.md, "Inspecting the media".
- `snapshot info|dump|show <file>` inspects a checkpoint without restoring
  it: its sections, the machine it holds, main or control storage, and the
  CSP's, a controller processor's or the MSP's registers.
- `snapshot show <file> disk` lists the 21ED drives' writes since power-on,
  including those kept only outside the volume (type and CE cylinders).
- `sector map` on a microcode machine lists the 21ED drives' writes, and
  `sector <n>` shows a sector the drive holds outside the volume.
