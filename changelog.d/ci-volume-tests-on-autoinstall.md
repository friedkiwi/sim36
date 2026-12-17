### Build

- The ci workflow now runs 30 of the volume gates on every pull request. They use a volume that `autoinstall` builds from the bitsavers media (release R5 with its licensed programs). Only the downloaded media are cached. The volume is built during the job, deleted at its end and never uploaded. The SonarQube workflow runs the same gates, so its coverage no longer depends only on the private volume.

### Testing

- Volume gates can now run on volumes built by `autoinstall`. A new fixture, `autoinstall_volume_<release>`, builds `<build>/autoinstall-volumes/<release>.img` from `SIM36_AUTOINSTALL_MEDIA`. For R5 it then uses CNFIGSSP to add display stations at 0.1 to 0.6. Each migrated gate names the releases it runs on and falls back to `SIM36_VOLUME`. `SIM36_VOLUME_SOURCE=licensed|autoinstall` forces one or the other, and `ctest -L autoinstall` runs the fixture and its gates. See "Volume gates" in docs/autoinstall.md.
- These gates now run on autoinstall volumes:
  - the SVC, timer, task, tape, printer and workstation probes and the monitor's volume commands, which pass on R3, R4, R5, R5.1 and SSP 5.1;
  - on R5, `multi_session_signon` and `create_media_volume`.

  The gates that check SSP 7.5's own UDT, nucleus state, menus, printer setup or communications configuration still need the licensed volume.
- The 5250 test driver now fills in the IPL sign-on's date and time when a fresh volume asks for them. It also answers SYS-5519 "Date not changed", and it matches field labels whatever their blanks ("Overrides ?").
