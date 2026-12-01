# Native Execution routing and lifecycle admission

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

The dispatch index itself is a pure build-and-read value relation, not
a mutable state machine.

## FF-owned lifecycle gate

Enable `PAL_NATIVE_EXECUTION_GATE_PILOT=1` at native bootstrap to select
both the native dispatch index and the gate; the route-only pilot remains
independent. The new capability is `EXECUTION_GATE_ENABLED=1`. The gate
is available without HTTP or History IR. Missing capabilities are explicit
startup failures, not silent fallback.

The gate is a single FF/libuv owner lane for the host's shared lifecycle
fence. Python synchronous compatibility callers may block independently of
the Python event loop, so this lane currently has its own native thread
rather than running on that loop. Only the FF owner mutates the waiting
queues, active reader count, writer and one-use ticket relations. New
readers cannot pass a waiting writer. Same-task nested async admissions
reuse an outer admission; child tasks do not. Typed outcomes distinguish
full ingress, invalid input, duplicate/stale ticket, closed and busy.
A failed grant delivery reclaims that exact ticket, and closing a live
gate refuses rather than dropping its ownership. The bounded FF ingress
reserves completion credits independently of submissions and observations.

The Portal adapter submits a non-recycled ticket with a receipt socket.
Async callers await the socket through the ordinary event loop without
dispatching an acquisition worker into Python's thread pool. Sync callers
wait on the same contract. Each grant has one exact release; cancelled
queued callers drain their grant and release without entering a handler.
Actual in-flight synchronous handler workers still drain under the existing
Python worker ownership contract before releasing the native fence. This
preserves the legacy cancellation semantics, including repeated cancellation.
The native owner never invokes Python callbacks or acquires the GIL.
Host shutdown closes the shared lane after module shutdown; extension
adoption shares the host's existing lane.

`lifecycle_gate_phase.inc` and `lifecycle_ticket_phase.inc` generate
the Jacquard occupancy and one-use ticket machines. The corresponding
TLA+ topology and bounded safety models verify coherent reader/writer
occupancy, writer preference and terminal ticket transitions. The
verifier compares the emitted relations and actually runs TLC; it also
checks that four intentionally broken models yield counterexamples.
The bounded model does not prove FF delivery, arbitrary payload guards,
OS receipt delivery, or actual worker completion: those require native
and compatibility behavior tests.

The remaining Execution effects deliberately stay with their current
owners: Python registry pointer publication and binding revocation,
author-owned Pydantic/custom and MCP schema validation, handlers,
output normalization, sidecar Portal RPC and Python worker completion.
The native gate fences those effects, not a second registry or permission
authority. Registry publication and revocation should migrate together,
rather than introducing a separate synchronous crossing for every
binding liveness read. Discovery maps remain immutable descriptive
generation projections. No sidecar or sandbox policy changes.

## Verify

```sh
cmake --build build/native-model --target native_execution_dispatch_driver
ctest --test-dir build/native-model -R '^native_execution_dispatch_test$'
cmake --build <ff-libuv-native-build> --target native_execution_gate_driver
ctest --test-dir <ff-libuv-native-build> -R '^native_execution_gate_test$'
python experiments/native_core/spec/check_execution_gate.py \
  --jacquard <pinned-jacquard-checkout> --jar <approved-tla2tools.jar> \
  --output <private-verification-directory>
build/native-model/native_execution_dispatch_driver --benchmark

PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest -q \
  tests/test_native_execution_dispatch.py tests/test_native_execution_gate.py tests/test_native_runtime_http.py
PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest -q \
  -p tests.native_execution_gate_plugin tests/test_capability_alias_routing.py \
  tests/test_immutable_tool_facade.py tests/test_execution_extension_admission.py
```

The independent drivers compile with exceptions disabled and optimizer
and UBSan checks. They cover manifest rejection, exact model/direct
routing, immutable old generations and simultaneous read-only lookups,
writer preference, exact ticket release, lost-receipt reclamation,
queued abandonment, bounded admission and concurrent producers.
The actual implementation still depends on normal STL/Portal/CPython
allocation behavior; OOM and whole-extension exception-disabled builds
are separate obligations. The benchmark measures only native selection
out of an already built immutable table, not handler latency or the
Python compatibility crossing.
