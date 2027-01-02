### Changes
- The microcode CSP runs faster. Its channel calls a card only when the card
  has something to do, not at every CSP instruction, and the run loop does less
  between two instructions. Guest timing is the same to the instruction, and
  checkpoints keep their format.

### Testing
- Unit tests compare a channel whose cards are called when due with one whose
  cards are called at every instruction, and cover media changed between two
  runs and a checkpoint of a card that was not called.
