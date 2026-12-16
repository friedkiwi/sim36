### Fixes
- The system console no longer stops responding when a TN5250 client answers a panel while the emulator is busy, for example when the host is under heavy load. A key could arrive after the emulator had checked for input but before it checked for attentions, or while SSP's console task was still between its write and its read. The emulator then took the key's attention as the console's power-on. It printed `station 0.0: bind/powerOn complete` and `prompt session ready`, the key never reached SSP, and SSP waited for it. A key now keeps its attention until its status reaches SSP, as the work-station controller keeps a power-on and a waiting key apart.
- An Attention or System Request key no longer clears the attention of a key that is still waiting for SSP to read it.
- With the experimental `ws_interactive` setting, a display that has already been presented no longer loses a key that arrives before SSP can read it.

### Testing
- New doctest cases replay the console events in the orders that failed: a key held while its task runs, a key whose attention rises between the two halves of one pass, an Attention key arriving while a key is held, and a held key on a display presented by `ws_interactive`.
