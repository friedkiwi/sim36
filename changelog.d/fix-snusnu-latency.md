### Changes
- The snusnu link's network thread no longer polls every 20 ms: it sleeps until
  a frame arrives, a timer is due or the emulator queues something, so a frame
  the guest sends leaves at once (it used to wait up to 20 ms) and an idle link
  wakes about once every two seconds instead of fifty times a second.
- `sim36_snusnu_probe --test-echoes N` measures the link's added latency, and
  `--idle-seconds` reports the network thread's idle wakeups on Linux.
