### Fixes
- On the microcode CSP a TN5250 client of the console gets every input field of the panel, so Tab moves between them. It was given only the field the cursor was in.
- On the microcode CSP a key the controller refuses shows its error code at a TN5250 client, and the client's Reset clears it. The console took no input after such an error until `send console reset`.
