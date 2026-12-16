### Changes

- When no machine model is set, `ipl` now chooses one from the attached media. It uses IBM's unit definition table on the disk if there is one. Otherwise, on a diskette IPL, it uses the IPL diskette's SSP product: 5727-SS1 is a 5360 and 5727-SS6 a 5364. Failing that, it uses the table SIM/36 wrote at the volume's last IPL, and finally advanced36. SSP 5.1, the 8-inch releases and SSP 7.5 now IPL without `set machine model`.
- `show machine` says where the model came from. `save config` writes the model only when it was set. `set machine model auto` returns to detection.
- Snapshots record where the model came from, so the checkpoint version is now 33, and older checkpoints are refused.
