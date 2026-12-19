### Build
- On Linux, CI fetches the licensed AS/36 test volume only once per push to
  main, in the SonarQube workflow's `licensed` job, which already runs every
  gate that needs it (`ctest -L volume -LE autoinstall`). The ci workflow's
  Linux job no longer fetches or attaches it. Its Windows job still does, as
  the only Windows run of those gates, now also limited to this repository,
  and it deletes the media checkout as soon as the image is expanded.
