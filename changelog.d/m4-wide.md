### Fixes
- On the microcode CSP, the console now shows SSP's 27 x 132 screens, such as the CATALOG listing. `console screen` shows 27 numbered rows of 132 columns, and its status line gives the screen size. A TN5250 client on the console gets the wide screen the way a native 27 x 132 display does: Clear Unit Alternate and then the whole screen, so connect it with a 27 x 132 terminal type (`IBM-3477-FG`, for example). A client that negotiated a 24 x 80 type is told once, as on any other display. Before this, the console drew only the first 24 rows of 80 columns.

### Testing
- `ssp_install_5362` also runs CATALOG after STATUS. It checks that the listing is drawn on a 27 x 132 screen, and that Enter at the listing's prompt brings back the 24 x 80 menu.
