# identity

Owns:
- persona bootstrap truth
- user preferences truth
- minimal durable pal state
- domain DTOs for pal identity

Does not own:
- llm prompt assembly
- channel transport
- memory packs
- execution logic
- task orchestration

Exposes:
- identity profiles and identity service
- `IdentityRepository`
- `IdentityService`

The selected native resident binds one `ResidentIdentity` Portal
service (`RESIDENT_IDENTITY_ENABLED=1`). The service composes the
existing SQLite repository and projection into a single leased FF owner.
The owner performs defaults, preference updates, refresh, profile reads
and pinned/candidate prompt selection. It prepares the complete projection
before publication; refusals preserve the last valid projection, and a
failure after a committed database update retains that committed extent.

`pal_native_identity_owner` is independently usable without a Python
interpreter and compiles with exceptions disabled. Its cold profile codec
preserves opaque preference JSON, arbitrary-size integer spelling,
ordered nested values and the established display representation using a
build-time Unicode table. Invalid persisted profile shapes fail explicitly.
The Python native service only converts typed receipts into public DTOs;
legacy repository/projection adapters remain for independent comparison.

TODO (post-cutover optimization, not a migration gate): measure whether
single-profile reads need a narrower receipt. The current service returns
the coherent pair for correctness.

The initializer's detached system text is a pinned view for the prompt
provider, not a second mutable persona. The native projection returns
the current candidate for an explicit epoch refresh; L1 remains the
authority that commits the new frozen preamble after successful Compact.
A cancelled candidate does not alter the committed prefix.

The independent human host binds the same repository in explicit read-only
mode on an FF storage lane. The lane owns both SQLite and the projection;
its closed read operation set admits inspect, refresh and combined
refresh/capture-prompt. The resident only receives the exact async value
receipt using the existing generated slot and notification fd. No SQLite
operation runs on the resident's steady-state event loop. SQLite uses
`SQLITE_OPEN_READONLY`; write commands are rejected before beginning a
transaction and no UPSERT statement is prepared.
The native bootstrap's `identity show --runtime-root <dir> [--json]`
reads both persisted identity rows in one transaction and uses the same
profile codec. It reports `source=persisted` and
`activation=not_requested`, never implying that a running resident
refreshed its frozen system message. Wide integers and opaque preference
values are not converted through floating-point or printed as prompt
display text. The existing online identity CLI can use the independent private host's
configuration socket; other production configuration and plugin routes
remain full-cutover requirements.
