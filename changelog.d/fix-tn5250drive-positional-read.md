### Testing
- The gates' 5250 client, `test/tn5250drive.py`, now answers the read
  commands the way a 5250 display does (5494 Functions Reference SC30-3533
  15.10 and 15.11, and lib5250).  Read Input Fields gets every format-table
  field at full length with no SBA orders and nulls sent as blanks, and only
  while some field's MDT is on.  Read MDT Fields and Read MDT Alternate get
  SBA plus data for each modified field with trailing nulls left off.  Only
  Enter, Roll, auto-enter and PF keys the SOH does not mask carry field data.
  MDT flags now stay on until a control character resets them, as on a
  display, where before the client cleared them after every reply.  Typing
  into a field leaves the rest of it null, as Field Exit does.  The new
  `tn5250drive_replies` test checks these records without an emulator.
