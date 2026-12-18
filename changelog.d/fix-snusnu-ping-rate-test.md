### Testing
- The snusnu link's ping-rate test now measures pings over the time that
  actually passed instead of a fixed one-second window, so a starved CI
  runner (seen on macOS) no longer fails it.
