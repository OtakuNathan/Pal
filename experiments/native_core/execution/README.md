# Native Execution routing (first execution ownership slice)

The immutable `DispatchIndex` owns generation-scoped alias and
canonical/target lookup. It compiles one typed manifest with alias,
invocation mode, provider visibility, canonical identity and opaque
one-based record/callback slots. Duplicate aliases, duplicate canonical
targets, duplicate/out-of-range slots, missing canonical groups and
invalid mode/visibility combinations are explicit failures. A failed
manifest has no usable partial table. A generation is immutable after
construction; readers do not mutate the table or need an index lock.

The native model selection performs a single alias lookup: a published
indirect native-function alias selects indirect mode only for the exact
provider-visible name. Hidden or whitespace-altered indirect aliases
still return the original wrong-mode rejection. Direct and indirect
resolution, registered canonical bindings, and sorted target discovery
use typed native receipts. An opaque slot maps to a compatibility
callable/record of the same captured generation; it is not a capability
grant. The Python adapter checks the receipt's slot and identity rather
than silently falling back to its old route dictionaries.

Enable `PAL_NATIVE_EXECUTION_PILOT=1` on a native resident. The
`EXECUTION_ROUTES_ENABLED=1` capability is part of the ordinary compiled
native extension, independent of HTTP and IR feature selection. Bootstrap
refuses an absent feature explicitly. Registry construction and its
atomic Python pointer publication are unchanged; the selected route
factory is carried through mount/unmount, implementation adoption, and
in-process Bunshin private/scoped generation compilation. Old generation
snapshots retain their immutable route data but cannot revive revoked
binding admission.

The remaining Execution effects deliberately stay with their current
owners: Python-authored Pydantic/custom and MCP schema validation,
handler and output normalization, sidecar Portal RPC, lifecycle gate,
worker cancellation and binding admission. No sidecar contract or
sandbox policy changes. Discovery maps remain immutable descriptive
generation projections; the selected native lookup does not use them
as a second dispatch authority. This tranche does not claim removal of
Python schema/handler allocations or a net resident memory saving.

The dispatch index itself is a pure build-and-read value relation, not
a new mutable state machine. Binding admission, worker completion and
mount/withdrawal still use the existing lifecycle authority; a future
native lifecycle owner must use Jacquard and a corresponding actual
TLC verification. An inventory-only check is not that verification.

## Verify

```sh
cmake --build build/native-model --target native_execution_dispatch_driver
ctest --test-dir build/native-model -R '^native_execution_dispatch_test$'
build/native-model/native_execution_dispatch_driver --benchmark

PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest -q \
  tests/test_native_execution_dispatch.py tests/test_native_runtime_http.py
PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest -q \
  -p tests.native_execution_dispatch_plugin tests/test_capability_alias_routing.py \
  tests/test_immutable_tool_facade.py tests/test_execution_extension_admission.py
```

The independent driver compiles with exceptions disabled and optimizer
and UBSan checks. It covers manifest rejection, exact model/direct
routing, immutable old generations and simultaneous read-only lookups.
The actual implementation still depends on normal STL/Portal/CPython
allocation behavior; OOM and whole-extension exception-disabled builds
are separate obligations. The benchmark measures only native selection
out of an already built immutable table, not handler latency or the
Python compatibility crossing.
