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
`IdentityProjection` Portal owner once. The repository remains the cold
database effect, publishing detached profile values after a read or
refresh; the native owner caches the current persona/preference data and
its derived prompt text in one publication. Python does not maintain a
second resident projection. Explicit introspection still returns the
existing Python DTOs. Arbitrary user-defined preference values keep their
legacy JSON and display spelling at the cold converter boundary.

The initializer's detached system text is a pinned view for the prompt
provider, not a second mutable persona. The native projection returns
the current candidate for an explicit epoch refresh; L1 remains the
authority that commits the new frozen preamble after successful Compact.
A cancelled candidate does not alter the committed prefix.
