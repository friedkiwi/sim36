### Fixes
- A task that ends no longer leaves its queued work behind. Timer and I/O requests it still had queued were kept, still naming the ended task. They are now removed when it ends, and its timers stop with it.
- The timer transient now handles the timer requests it used to stop the machine on: asking how long a timer has left without cancelling it, waiting for a timer to expire, cancelling a timer with its remaining time in seconds or timer units, and converting a time value. Every timer request now gets the date written back, as on the real machine.
- Timers are kept in the system's own storage, so a snapshot carries them with nothing else to save. Snapshots are now version 33, and files from earlier versions are refused.
