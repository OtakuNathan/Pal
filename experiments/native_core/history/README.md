# Native HistoryRoot cut authority (first production seam)

The root's incarnation, cut position/ID/revision and left replacement
generation belong to one selected owner, not to a Python copy and a C++
copy. The native `CutAuthority` is a typed owner-local value authority.
It validates the expected stamp (CAS), monotonic promotion, installation
generation, reset and explicitly validated restore. A generated Jacquard
`HistoryCutTxn` owns Idle/Prepared; prepare reserves one ticket and moves
prepared metadata into the slot, publish/abort consume that exact ticket.
Read returns the previously committed stamp during preparation. Tickets
are not recycled. Foreign-thread calls refuse before touching mutable
state. The core business path returns typed status/receipts and compiles
with exceptions disabled in the standalone contract driver.

The Portal compatibility edge exposes `HistoryCut` with typed record
converters, not JSON messages or a second FF hop. The Python owner loop
constructs one instance per root. The native bootstrap can select this
actual implementation with `PAL_NATIVE_HISTORY_CUT_PILOT=1` when running
the native resident; an unavailable declared feature is an explicit
startup error. The legacy owner is still selected by the ordinary path
and explicit Python rollback. `MemoryService.borrow_context` propagates
the factory but creates a separate owner and private tail.

The existing HistoryRoot facade owns the physical L1 store, compact-run
payload and phase, and actual closed-prefix/content/transport-receipt
guards during this tranche. No native metadata operation pretends to
validate those external facts. A store mutation prepares and validates
before publication, checks reentrant changes and the final compact
guard, commits the already-reserved cut in the same non-awaiting section
before ownership listeners, and aborts the reservation if preparation
fails. Accepted submission receipts must match the actual closed prefix
through the proposed physical position, not just a count/forged target.
Compact installation and reset update cut and visible payload together.
A failed validator must not leave a partially changed cut.

This is genuine opt-in production composition of cut metadata, not yet a
replacement L1 payload store or the native compact-run phase/terminal
archive. Actual L/R wire projection, native turn/message authority,
model-service mounting and mmap persistence remain subsequent gates.
STL/Portal/CPython allocation failure and an exception-disabled integrated
extension remain separate design/build obligations; the prepared native
metadata publish itself does not allocate. No runtime lifecycle callback
runs inside the generated state machine.

## Verify

```sh
cmake --build build/native-model --target native_history_cut_driver -j1
ctest --test-dir build/native-model -R '^native_history_cut_test$'
python experiments/native_core/spec/check_history_cut.py \
  --jacquard <pinned-jacquard-source-root> --jar <approved-tla2tools.jar> \
  --output /tmp/pal-history-cut-formal

# After building the private _pal_native_resident extension:
PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest -q \
  tests/test_native_history_cut.py tests/test_native_runtime_http.py
PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest \
  -p tests.native_history_owner_plugin -q tests/test_history_root_authority.py \
  tests/test_history_listener_noexcept.py tests/test_v3_h02_graceful_recovery.py
```

The conformance plugin deliberately selects the native owner in existing
HistoryRoot tests. This is separate from the actual bootstrap test with
the pilot environment flag. The generated TLA models check the accepted
reservation/publication topology and bounded abstract version facts,
including required counterexamples from early-publish/overlapping-prepare
mutants. Actual cut identity and Python L1 guard/effect correctness are
cross-boundary runtime obligations, not a claim made by the TLA topology.
