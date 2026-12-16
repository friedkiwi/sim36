### Fixes
- On SSP release 5, applying a new configuration with CNFIGSSP option 12 no longer loops forever without a message. A timer that SSP registers through the control-storage timer transient now expires once and posts its owner. The work-station control task therefore ends after IPL, as it does on a real machine, and the suspend step the apply runs first can now proceed.

### Changes
- The timer transient now accepts any request whose interval is in timer units or in seconds, not only the few recognised shapes. A request that asks to be posted keeps its element on system queue 29 until the timer expires or is cancelled. None of these timers re-arms daily any more. The `timers` command shows each expiry as one shot.
