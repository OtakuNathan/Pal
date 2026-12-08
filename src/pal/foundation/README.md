# foundation

Owns:
- async and process-facing infrastructure contracts
- database lifecycle, transaction scope, external-schema assumptions, raw SQL hook registry
- shared low-level primitives that do not carry business semantics
- owned worker joining through repeated cancellation, preserving worker failures as cancellation causes
- generation-fenced ownership for fd-backed resource graphs

Does not own:
- memory semantics
- channel routing policy
- execution governance
- tasking rules

Exposes:
- `LifecycleGatePort` (generic synchronous/asynchronous lifecycle admission)
- `WriterPreferredRWGate` (portable cancellation-safe implementation)
- `native_lifecycle_gate.NativeLifecycleGate` (typed native FF gate adapter)
- `EventEnvelope`
- `PalV2Database`
- `sqlite_database.OwnedSqliteDatabase`
- `RawSQLHookRegistry`
- `RepositoryBase`
- `FdLease`, `FdCapability`, and `FdCancellationControl`
- `bwrap_permissions.DirectoryPermissions` mounts a tree with a chosen root
  access mode, writable subdirectories and protected paths. Its `mount_into`
  method returns exact file grants for a private editor. All paths in a grant
  are relative to the mounted tree.
- `bwrap_companion` launches a worker and its helper in separate bubblewrap
  namespaces within the same owned process group. An anonymous socket connects
  each pair. The helper alone receives the writable shadow mounts.
- owner-side error presentation: `exception_reason` logs complete redacted
  evidence and returns a concise cause; `diagnostic_reason` handles external
  reports. These helpers never infer execution effects or recovery policy

Cause selection follows explicit `raise ... from ...` chains. Implicit exception
context can describe an earlier operation whose recovery failed, so it remains
log evidence rather than replacing the current failure. Owner-authored public
reasons preserve operation facts such as an already-applied write, including
when reached through an explicit cause chain or an exception group.
Cause projection removes frames and redundant wrappers without a default
character cap; long causes and recovery facts remain intact. Display surfaces
that need a preview must request an explicit limit.

`fd_lease` treats an SDK client, socket, and their hidden responses or streams
as one private resource graph. I/O requires a generation-fenced
capability; operations may return detached value data only, so the raw graph
and nested handles cannot be exported. Retiring prevents new acquisition
while existing capabilities drain. Cancellation is signal-only. Forced revoke
tombstones existing capabilities and invokes resource-specific interrupts,
then waits for admitted calls to quiesce before the one physical close. A
drain timeout does not close: the still-bound graph is held strongly in
quarantine rather than risking fd reuse. A closer must explicitly prove
detachment before the slot may publish a new generation.

Subprocess ownership stays with the component that spawned the process. Its
private ``Popen``/``asyncio.subprocess.Process`` reference is the only control
authority; numeric PIDs and PGIDs are never durable capabilities. Cancellation
derives a group id from the currently owned process for one terminal signal,
then discards that authority and waits only for the direct child.

The executable lifecycle model is `spec/foundation/FdLeaseLifecycle.tla`. It
imports `FdLeaseImplementationTopology.tla`, which is generated from the exact
control and capability transition tables used by `fd_lease.py`. The check
script verifies the safe model and requires both cached-fd reuse and premature
generation publication to produce counterexamples.

Rule:
- schema migration is external to `PalV2`
- runtime initialization assumes the database has already been migrated or
  otherwise prepared before startup

`OwnedSqliteDatabase` owns every Peewee worker connection. After the caller has
drained admitted operations, owner cleanup closes them under Peewee's connection
lock and clears their actual thread state. Failed closes retain ownership for
retry and do not prevent cleanup of other connections; Memory retains its reader
lease until cleanup succeeds. Per-thread connection contexts retain Peewee's
ordinary scope, and later explicit reuse opens fresh connections. No per-query
health checks are added.

`WriterPreferredRWGate` fences tools and local control calls against lifecycle
writers. An async task can nest shared calls under its admitted reader even when
a writer is waiting; child tasks acquire independent leases. Cancellation drains
pending acquisition before releasing it, including repeated cancellation.
An exclusive async owner can nest notifications under its writer. Upgrading an
admitted shared call to exclusive access is rejected; callers must declare their
exclusive or owner-managed admission at the outer boundary.

The native lifecycle adapter implements the same fence contract when
explicitly chosen at host bootstrap. The native owner holds occupancy,
writer preference and exact ticket release; a receipt socket carries one
typed grant or refusal. Async acquisition awaits the socket rather than
a blocked Python thread-pool worker. Python retains task-local reentry and
actual worker-join obligations. A busy native gate refuses to close;
it does not discard active leases. The native lane is joined at host stop.

When the optional native registry capability is selected, the adapter
carries opaque mount identities and revision/membership receipts to the
same FF owner. A guarded lease embeds the mount identity in its submit
request; reentry or owner-managed admission can request a mount check
without a second lease. The adapter never interprets the tool surface,
callback or permission contract. Terminal refusal needs no second
abandon command.

The optional worker capability on the same gate issues and settles
opaque worker tickets. Its adapter passes only an actual current-task
parent lease; copied task context cannot lend that identity to a child.
It has no Python callback execution authority. Claim, cancellation,
and the terminal observations are typed native receipts; the caller
must retain the actual worker Future until it provides terminal evidence.

### Service log masking boundary

Native CLI startup binds a versioned Portal service-log redaction policy.
Python handlers and the macOS unified-log string adapter consume the same
bound function; neither chooses a different masking implementation per
message. The C++ implementation reuses the existing archive redactor's
four service-log rules in their original order. It takes and returns
owning values, with explicit masking failure; no shared text state or
new state machine is needed. A failed conversion or invalid receipt
produces a static refusal rather than a raw message or Python logging's
unredacted error dump. Explicit portable startup retains the Python rules.
This is a log protection boundary, not a claim about all diagnostic
producers or all possible secret formats.

### Passive native ABI binding

Domain facades declare the native constructor and version attributes in
their own protocols. `bind_native_factory` checks that declaration at cold
binding and returns the actual constructor; `require_native_version` checks
an explicitly declared version. Missing or mismatched declarations refuse
startup, with no alternate implementation chosen. Constructor invocation
is outside the declaration check so its failures cannot be mislabeled as
missing ABI. This does not alter runtime business validation.
