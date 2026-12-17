### Fixes

- BASIC's first RUN after an APPC session started could stop the machine with an SRC CHECK (`SVC 2C ... XR1 is neither a storage block nor a program block`). It happened when the concentrator answered more slowly than a local one, as the public snusnu concentrator does. With that timing, SSP starts the PING session before the CNOS session's UNBIND response arrives, so the APPC task briefly holds two type-FF task work spaces. SSP's SVC 35 delete for the old session names its own work space at parameter list +9..11. SIM/36 ignored that address and deleted the newest work space of the type, which belonged to the new session. SVC 35 now does what `nucwrk` does: a nonzero address at +9..11 selects exactly that work space, for a delete and for a conditional create. A conditional create with such an address used to be refused.
- A communications line no longer corrupts the system queue space. The line model gave back its #CARW parameter blocks and read blocks with the length it had asked for, not the larger size the heap had carved out: 19 bytes of a 32-byte #CARW block, 620 of a 768-byte read block. The free lists and the ownership journal then disagreed, which the `csp` trace reported as `SQS INVARIANT VIOLATION` from the first ENABLE on. The line model's storage now goes back whole.

### Testing

- A unit test creates two task work spaces of one type and checks that an SVC 35 delete or conditional create naming one of them finds that one. It also checks that a name not on the chain is not found, and that without a name the type search still works.
- A unit test assigns and frees a #CARW block and a read block through the line model's host hooks, then checks that the heap's used count returns to where it started and that its invariants hold.
