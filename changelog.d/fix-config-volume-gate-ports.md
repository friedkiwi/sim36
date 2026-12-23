### Testing
- The `config_volume` gate opens the station ports when it reloads its saved
  configuration, so it now runs isolated like the other gates that use them.
  It used to fail when another SIM/36 on the same host had one of the ports.
