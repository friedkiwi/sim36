### Changes
- The control storage processor contract is split in two: `processors::MspServiceHost`, the calls the main storage processor makes while it executes, and `processors::IControlProcessor`, the machine-level duties together with the processor's kind. The machine now holds the latter. The run loop picks its loop by that kind, and the monitor commands that need the native model reach it through a checked accessor. This prepares for a control processor that runs CSP microcode. Nothing the guest or the operator sees changes.

### Testing
- A unit test checks that the machine's control processor is the native model, and that it is reached through the checked accessors.
