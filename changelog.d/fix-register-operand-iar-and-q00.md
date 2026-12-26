### Fixes
- Store Register, Add to Register and Subtract from Register with a Q-byte of
  00 are now ignored, as the principles of operation say.  Store Register used
  to store XR1, and the other two changed the program status register.
- Store Register, Add to Register and Subtract from Register now see the
  address of the next instruction when they name the instruction address
  register.  They used the address of the instruction itself.
