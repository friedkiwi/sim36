### Features
- The microcode CSP runs the 5362's customer setup diskette (DSKT01) from
  power-on to the Configure-Customize program's first menu on the system
  console: the device self tests, the work station controller's own code,
  and the console. `images/selftest-5362.sim` is a template, and
  docs/hardware-csp.md section 19 says how to run it. The `selftest_5362`
  gate (label `firmware`) checks it when given the ROS and the diskette.
- `set machine ipl-option <hex4>` sets the panel's IPL option the microcode
  CSP's ROS and diagnostics read; 1000 is the setup guide's checkout, 0000
  (the default) the fixed-disk problem determination.
- The 5362 on the microcode CSP has its data storage attachment with the
  diskette and the 21ED fixed disk, the work station controller with its
  own processor, and a twinax console. A 60 MB or 120 MB disk0 gives the
  60 MB machine with one or two drives on the second attachment.
- ImageDisk captures mount directly as diskettes, with their deleted-data
  marks. Attached read-write, an ImageDisk diskette changes only in memory.
- `trace ws` logs every twinax message on the microcode CSP's console.
