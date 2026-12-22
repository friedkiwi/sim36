### Fixes
- Decimal instructions treat a B zone as minus, as they already treated a D
  zone, and `ZAZ` gives a zero a plus sign whatever its sign was. `ED` sets
  its status byte the way the System/36 Functions Reference describes when the
  edit pattern has no replaceable byte or ends in a fixed character.
