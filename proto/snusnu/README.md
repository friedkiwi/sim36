# Vendored snusnu protocol definitions

`snusnu_ws_v1.proto` and `snusnu_routes_v1.proto` are unmodified copies of
`proto/` in the snusnu repository (github.com/friedkiwi/snusnu), taken at
commit `2ff8daf29b8b4b8f44674cd8ce88f26ae5d952a9`.  The files themselves last
changed in snusnu commit `dad615a356307123caf322d9a07f5c24807da268`.

They define the router-to-concentrator WebSocket protocol (`snusnu.v1` and
`snusnu.v2`).  CMake compiles them with `protobuf_generate` into the
`sim36_snusnu_wire` library; only `src/Host/SnusnuProtocol.cpp` and the tests
use the generated types.

To update: copy both files from a newer snusnu commit, update the commit
above, and run the unit tests (`ctest -L unit`) and the `snusnu_qa` gate.
