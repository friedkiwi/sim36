### Fixes

- Leaving a help panel with Enter no longer hangs the display that the help was called from. Typing a value and pressing Enter afterwards, as in CNFIGICF after Help, now reaches the program again, on the console and on TN5250 stations alike. Two emulator faults caused the hang. A task that had waited for a Test and Set bit (SVC 23) ran the call a second time when it was woken, and then waited for ever on the bit it had just set. The read that followed the help panel also returned the old Enter that closed the panel instead of the operator's new answer.
