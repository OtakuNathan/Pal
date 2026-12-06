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

In the selected native resident, bootstrap binds the typed
`IdentityRepository` and `IdentityProjection` Portal owners once.
The durable repository reads the existing SQLite persona/preference tables
on its leased FF lane, with coherent read snapshots and atomic defaults/
timezone transactions. It does not create a second database. The
projection owner caches the current data and derived prompt text in one
publication. Python holds neither a second resident projection nor a
Peewee identity repository on this path. Explicit introspection still
returns the existing Python DTOs. Arbitrary user preference JSON and its
legacy display spelling remain a cold converter obligation; no Python
JSON conversion occurs on ordinary prompt reads.

The initializer's detached system text is a pinned view for the prompt
provider, not a second mutable persona. The native projection returns
the current candidate for an explicit epoch refresh; L1 remains the
authority that commits the new frozen preamble after successful Compact.
A cancelled candidate does not alter the committed prefix.
