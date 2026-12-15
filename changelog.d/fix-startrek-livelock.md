### Fixes
- A task suspended inside a system transient (a module run in place at real address 1000) could be dispatched again after another task had loaded a different transient over it. It then resumed in the other module's code. Under host load this intermittently sent a high-priority job task through the wrong module into an endless chain walk, and a workstation program such as STARTREK stopped responding to input. The displaced module's image is now kept when another transient replaces it, and is put back, with the working storage the module had stored inside it, before any task suspended in it resumes. This happens both when the task is dispatched and when a caller is returned to.

### Changes
- Snapshot files are now version 25, because they also record the images of displaced system transients. Version 24 snapshots are refused.
