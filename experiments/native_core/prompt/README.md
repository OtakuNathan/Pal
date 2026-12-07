# Native prompt layout and stable epoch

`Layout` is an owning-value, exception-disabled fragment placement relation.
It has no state machine or scheduler. The Portal boundary transfers normalized
section/target identifiers, authored ordering facts, and source ordinals, not
fragment body JSON. It validates section/target compatibility, default block
identities/titles, empty protocol fragments, and stable ordering of the four
prompt regions. System/developer grouping, default-instruction wrappers,
and XML section rendering are also native owning-value operations. The
versioned text-render contract now also owns user-context text placement,
reminder markup, attribute-label normalization, Unicode edge trimming and
coalescing adjacent user documents. The v2 normalization receipt describes
exact consecutive group extents and opaque non-text part ordinals; no
other role payload is passed to the normalizer.
Python still supplies authored plugin bodies, alias text projection, artifact
resolution, opaque non-text parts, and debug views. Native refusal is not retried
as a Python plan; the existing public validation message is constructed on the
refusal path only.

The process selects `PROMPT_LAYOUT_ENABLED` at Bootstrap (or explicit
`PAL_NATIVE_PROMPT_LAYOUT_PILOT=1`). The stateless binding is also reused by
resident temporary turns. A portable profile is the independent reference.

Prompt preamble ownership is in the native L1 table, not the layout compiler.
A frozen preamble is bound to the history root incarnation plus its committed
left replacement generation. The first admitted record of an epoch retains
the preamble in its existing persisted prompt-context metadata. Every later
record naming that epoch must agree exactly. A warm lookup supplies only an
immutable token receipt and retains the same detached compatibility view; no
history scan or wire reserialization is required to obtain the pin. Prepared
records cannot change a visible pin; publication splices prepared index nodes
and compact/restore/reset replace the corresponding table payload together.

Persona and other stable preamble values only change when a new compact
epoch is admitted; a failed/cancelled compact does not change them. Warm
requests skip stable system/developer rendering and reuse the exact frozen
Tool IR definitions. On the admitted native L1 surface, both cold and warm epochs consume
the native placement receipt directly at the Python edge: only actual
candidate blocks become authored-text DTOs; section identities and
history-state metadata are detached without constructing a full PromptIR
or normalizing a discarded conversation. The version 2 prompt surface contract returns the section ledger, history-state
identity/ordinal rows, candidate placements, and cold instruction groups from
a single native layout compilation. At a cold epoch the system and developer
rows are grouped within that compilation; the existing owner-local alias
projection is applied to each group before native rendering. A warm compile
accepts no instruction bodies and returns no instruction groups. Only their
actual rendered text enters the canonical request facade. At a warm epoch
the pinned preamble produces no new instruction document. The epoch also retains baseline instruction coverage so
a changed dynamic plugin contributor is appended to R rather than mistaken
for already-frozen text. Persona
is not emitted as a mid-epoch developer correction. The plugin still owns
configuration and supplies the candidate values when the new epoch is needed.
Explicit unmarked legacy context and the old date-pin compatibility path are
retained. This does not yet remove all Python fragment collection, rendering,
full-history compatibility views, or provider-specific request policy.


### Contribution identities

Native Resident bootstrap binds `PROMPT_FRAGMENT_REGISTRY_ENABLED=1`.
The passive owner stores contribution provider/module identities and their
registration order, refuses collisions, and withdraws exact providers by
identity or module. The callback facade preserves idempotent registration of
the same Python provider object. Ordering comes from one committed native
view rather than the callback dictionary. The derived public module inventory
preserves the portable empty-bucket convention. Callback execution and
fragment contribution content remain the responsibility of the existing
plugin adapter; this registry grants no new tool or lifecycle authority.
The portable profile uses its original registry. The standalone native owner is resident-affine, with typed refusal
for foreign threads and ABI versions. The existing Python plugin host
drains its quiescent lifecycle on a Python worker; the Portal adapter
therefore uses an explicitly shared Lease and the owning interpreter's
GIL for serialized passive value access. It acquires no additional lock,
does not release the GIL during access, and rejects a foreign interpreter
or a free-threaded adapter build. No native owner thread or asynchronous
callback touches the adapter value. This preserves the existing lifecycle
serialization contract until that outer owner itself is migrated.
