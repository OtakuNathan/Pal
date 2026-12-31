# Native prompt layout and stable epoch

`Layout` is an owning-value, exception-disabled fragment placement relation.
It has no state machine or scheduler. The Portal boundary transfers normalized
section/target identifiers, authored ordering facts, and source ordinals, not
fragment body JSON. It validates section/target compatibility, default block
identities/titles, empty protocol fragments, and stable ordering of the four
prompt regions. System/developer grouping, compatibility wrappers,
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
`PAL_NATIVE_PROMPT_LAYOUT_PILOT=1`). The selected binding also requires
`PROMPT_FRAGMENT_ORDER_ENABLED=1`: authored values arrive in provider
registration/emission order, with their explicit priorities. The native
layout applies the legacy stable priority order before region placement;
overlays follow authored contributions, and all receipts (including refusal
ordinals) continue to identify the original source rows. Python retains
only callback collection and detached public inspection ordering on the
native path, not a presort of incoming layout values. This applies to
ordinary layout and cold/warm L1 surface compilation. Failure-specific
prompt composition still uses its existing separate path. The stateless
binding is also reused by resident temporary turns. A portable profile
is the independent reference.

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

### Native retained projection (History to Model)

`ModelProjection` captures an already-published active record and its exact
settled selection directly from the native History owner. Its preamble
comes from the active record's committed prompt epoch; it does not accept
a rebuilt preamble from the model request facade. The selection cache
retains the native sealed batch series (not the raw record views); R-only
publication leaves that series intact, and a closed-record publication
invalidates it. The new capture therefore needs no settled-record scan on
a repeated selection during an active round.

One detached value supplies both the typed catalogue measurement and its
retained wire layout. The caller must join the actual ModelHost operation
ticket to obtain the corresponding preparation receipt, then bind it
against the current native table, selection and active-record token.
A stale table/selection or R mutation is a before-submission refusal.
A clean local budget returns a typed opening; count, compact and other
model decisions are returned unchanged. The bind also verifies the
catalogue and measured active pin. The model owner still controls policy,
shape, provider admission, and physical transport.

The independent native consumer exercises the actual no-exception Model
Host, History, and FF Memory checkpoint libraries using explicit
ordinary text inputs. Both ordinary JSON and SSE fixtures verify that an
unsubmitted measurement superseded by a user clarification is refused,
the settled pin is reused, and the second request after an authenticated
checkpoint restore retains the exact fixed prompt and prior conversation.
No CPython business object participates. This is not yet the complete
TurnProgram consumer: dynamic plugin contributions, the frozen tool
surface, compact/count continuations and global resident lifecycle remain
separate integration gates. Existing transport/range assembly may still
walk sealed batch descriptors; no claim of constant-time provider wire
construction is made.

### Native fixed-instruction epoch composition

The independent `pal_native_prompt_owner` library owns the native
composition of existing Layout, L1 surface, renderer and History prompt
plan. `observe_epoch` derives the portable epoch spelling from the
**committed** CutAuthority incarnation and left generation, then reads
only the native table/preamble identity. The caller does not author an
epoch or return a serialized preamble. A promotion changes the cut
revision, not the prompt epoch.

A cold input supplies author-normalized fragment text. Native placement and
rendering produce sealed system and
developer messages; `PromptPlanInput` accepts that typed batch directly.
The durable state retains the existing canonical schema (the cold codec
still converts the sealed messages to the persistent JSON value).
On a warm input, fixed system/persona text is unnecessary and is not
rendered. Changed developer contributions are mapped to their native
context keys and admitted through the existing source/coverage ledger.
Non-text reference and event values remain explicit author contributions;
the composition checks their placement identity and preserves their
typed payload. Runtime placement is supplied explicitly by the bound
strategy, not inferred from a provider identity here.

The library returns the original native table mutation and ownership
evidence. Nothing is visible before publication. The enclosing owner
must join the existing reference-protection contract when applicable,
revalidate the observed cut/table/active token and publish or abort the
actual table candidate without an intervening owner change. This is a
composition of the existing Jacquard transactions, not another state
machine or another mutable prompt owner.

The independent text consumer uses this actual library instead of
hand-constructing prompt metadata. A private epoch-only test exercises
aborted cold preparation, warm pin reuse with changed developer text
and a deferred persona edit, supplied reminder placement, promotion
without thaw, and stale preparation after a committed cut-generation
change. The latter is a detached cut authority test, not physical
compact installation. The ordinary JSON/SSE checkpoint restart fixture
uses the same native assembly, with the original independent legacy
renderer optionally invoked in a separate interpreter for wire text
parity. Actual plugin callback collection and final Resident
TurnProgram integration remain open.


Cold switch advice now invokes `prepare_fixed_epoch`, a read-only
projection sharing the actual layout/author validation and fixed
system/developer renderer with `prepare_epoch`. The exact same epoch
and author inputs produce the exact same sealed message records as
the transaction's installed preamble. It does not create a table
candidate, change the cut, or authorize generation. Cold handoff
source/target inputs reuse the same typed fixed-message validation;
warm advice continues to consume the committed pin. A prospective
next-epoch candidate may be passed to a confirmed portable handoff
for post-compact target assessment, independently of the source seal.

The native next-epoch projection uses the actual committed cut
incarnation/generation to construct the successor message IDs and
instruction baseline before compact. The detached baseline uses the
existing planner's initial instruction-source ledger, not a second
digest/coverage algorithm. The native History installation publishes
that candidate with the new summary in the same table/cut/checkpoint
transaction. Cold read-only advice still cannot publish anything;
post-compact advice observes the newly committed pin. The actual
driver verifies canonical message equality and the initial baseline
against normal native cold PromptPlan publication.

### Static repository-working contribution

The native human preamble uses `src/prompt/repository_guidance.txt`.
CMake embeds the text at configure time and tracks resource changes.
The portable Python and software-role guidance retains its existing resource.
The resident presents repository procedures once in `repository_guidance`.

`EpochContribution::lifetime` distinguishes ordinary refreshable
contributors from an explicitly fixed epoch instruction. Fixed authors
must be actual system/developer text contributions, not an overlay,
protocol placeholder or opaque context. The owner renders them in the
cold fixed preamble and excludes them from the dynamic instruction
source ledger. They therefore cannot generate an R correction or
withdrawal on a warm epoch merely because the configured authors
changed. Identity-backed native human composition supplies the built-in
repository author only when preparing a new epoch (including cold
model-switch advice and the compact/handoff successor); explicit v1
fixture preambles retain their existing contract. Reset admits the next
cold configuration through the same owner. No tool surface or
execution authority changes.

### Installed Native checklist prompt observation

The actual ordinary Native Dialogue Owner now consumes the restored
Checklist owner's typed active/remaining observation before prompt
preparation. An unmounted owner and a mounted inactive checklist are
distinct. It supplies the existing history fact planner with the
ordinary selected history's checklist evidence, not the checkpoint
DTO or a second progress store. The selection caches only existing
immutable indexed checklist pins; a closed-history replacement clears
the cache with the selected series. The following model preparation
reuses that selection. The planner emits the established runtime fact
on change and does not repeat it on a warm unchanged history. Completed
steps and owner-only fields do not reach the shape codec as metadata.
Compact replaces the prior evidence; the still-active owner contributes
again in the new epoch, while reset clears the owner and old evidence.
This is passive authored prompt context only, not tool access or a
claim that checklist items establish task completion.

### Static core system-instruction authors

The native human preamble is assembled from the profile, the reviewed rules
in `src/prompt/core_instruction_policy.json`, repository guidance, Execution
and mounted module contributions. CMake validates the section inventory
and embeds the policies. The maintenance reference in `pal.core.prompt`
uses these same sources. The Python package links to the JSON above,
`src/prompt/repository_guidance.txt` and `src/execution/prompt_guidance.txt`.
The wheel contains ordinary copies of all three resources. The frozen
Python oracle owns its older policy under `tests/legacy_host/`.

Existing persona settings remain intact. The
projection omits exact copies of the three original honesty defaults and
keeps custom policy entries in order.

Each fixed section appears once per role. Contributions retain their
layout order within the section, separated by one blank line. The
`priority` section defines overridable methods. The fixed resident
preamble has no nested `pal_defaults`. Explicit fixture preambles and
dynamic context retain their own rendering contracts.

The final optional developer section contains escaped UTF-8 personal
background with a local reminder that it grants no authority.
Both earlier XML cards and legacy JSON cards remain recognizable during compact and
recovery. A restored conversation retains its committed bytes until a
new prefix is published by compact, reset or handoff.

The independent sample in
`tests/isolated_demo/developer/resident_preamble.txt` records the decoded
HTTP text for a synthetic identity and active Checklist, Skill and Memory.
Only the archive directory varies. Review changes to this sample alongside
the authoring resources. Run `tests/test_native_preamble.py` with an
isolated installed prefix and the clean legacy memory fixture checkout.
Responses retains both roles, Chat Completions merges them into a system
message, Anthropic uses two system blocks and Gemini joins them in
`system_instruction`. Protocol JSON escaping is decoded before comparison.

### Read-only model advice continuity

Independent model-switch advice consumes the preserved closed selection
and the History owner's control projection at the observed cut. It no
longer unconditionally prefixes a summary before historical developer
instructions. The exact native standalone seed or one-batch adjusted
series is used for the full measurement; the fixed-only baseline
remains the original fixed pin. Both legacy anchored text and a
cut-owned standalone seed follow the existing control placement rules.
Missing anchors are interpreted read-only, never persisted by advice.
Repeated advice reuses the same adjusted series. Neither projection
grants submission authority.

The human one-shot side question uses that same closed continuity
operation in its borrowed-ordinary scope. The idle model-advice
scope still requires exact preserved closed history. The borrowed
scope intentionally omits expired next-user instruction ranges and
never includes the active main record. The cold selection retains the
exact selected record keys with its native series, so a one-batch
adjustment cannot address a different physical record. The current
summary identity is revalidated before a cached adjustment is reused.
Active-only publication keeps the borrowed series intact. Neither
scope persists an anchor or alters the main conversation.

The private user input asks the model to inspect information only and to
defer changes to the main conversation. Side questions share the ordinary
catalogue, preamble, direct and indirect routes, and execution permissions.
The instruction itself provides no enforcement. Reads in the private scope
cannot grant overwrite authority to the main turn.

### Ordinary standalone continuity placement

The independent ordinary model projection now treats its existing
standalone continuity seal as a value to be placed, not an unconditional
append to the fixed preamble. The selected History owner records the
first non-header position on cold L selection. A seed goes after leading
historical system/developer messages and before the first ordinary
history message. If the boundary lies in an active header-only prefix,
only the detached R ranges change. Otherwise, a single adjusted L
series is retained across active-only publications, with fixed preamble
and other batch pins unchanged. Duplicate continuity or a changed
summary/selection is a typed refusal. This operation does not bind or
persist a legacy unowned text-summary anchor; that migration remains
separate.

The independent ordinary projection now reads the actual cut before
placing a canonical closed summary seal. A cut-owned or opaque seed
uses standalone placement; an unowned text seed uses its persisted
legacy anchor. An absent anchor is bound once through the existing
native prepared metadata transaction against exact visible IDs, then
the data selection is recaptured. A selected L anchor changes only one
cold batch and reuses that series; a selected R anchor changes one
message range. A missing persisted anchor target uses the standalone
view without rewriting its stored identity. The retained preparation
revalidates the exact cut stamp as well as table/selection/active token.
This does not change tool or generation authority.

The detached ordinary summary seal selects the exact published
source message (including its position inside a legacy mixed record).
The existing standalone fast path and the detached owner path share
the same record-token-bound seal construction. Other messages in
that closed record remain in the regular semantic projection; a
raw summary is not projected twice.

### Tool guidance and committed prefixes

For persisted identities the resident samples the installed tool generation
when opening a cold epoch or preparing its successor. Execution supplies
discovery instructions. The direct `search_tools` description gives stable
examples of first-party domains. Use `search_tools()` for live availability,
pass a domain alone to browse it, or omit the domain to search across
providers. The facet supplies static developer
contributions by value. The prompt owner assigns roles, applies the layout
and commits the fixed preamble. Cold switch advice also uses this source.
Explicit fixture preambles retain their own contract.

A generation change can update routing immediately. A warm request reuses
its committed preamble even if a plugin was detached. Compact builds a new
preamble from the current generation. Never use old guidance as execution authority. The installed fresh wizard regression
exercises this distinction through the socket and an offline provider.
