# memory

Owns:
- `/memory_review` parsing, review decisions and presentation; replies use Core's control port
- L3 provider publication and selection
- compact capture, archive staging and candidate installation
- borrowed closed L1 prefixes with private transient tails
- runtime-owned L1 history, with an encrypted resident baseline, incremental
  admission/round journal and a full clean-shutdown checkpoint
- durable `L3` provider contract; the SQLite-vec implementation is a plugin
- `pal.memory.persistence`: resident recovery and the separate searchable dialogue archive
- memory pack projection
- shared L3 recall and prompt projection, plus L2 heat on the portable Pal core
- atomic replacement and rollback of an already validated compact summary

Small JSON sidecars such as Dreaming failure reports use
`pal.memory.persistence.atomic_json` without importing the resident
checkpoint store. The writer owns a temporary file only after exclusive
creation succeeds. A successful rename followed by a failed directory
sync leaves a visible file with unconfirmed durability. Callers must
handle the error even if they can already read the replacement.

Does not own:
- channel state
- execution policy
- worker lifecycle
- service lifecycle
- compaction prompts, schemas, retry policy, or host
  semantic preferences

In Native Bootstrap the L3 provider directory owns ordered registration and
exact generation identity, plus the selected provider ID and first-provider
default adoption. Its membership relation reuses the generated module-name
ownership reducer. The Python registry facade keeps only opaque provider
objects keyed by the returned payload ticket; a detached inventory is not
an alternate registration authority. A withdrawn selected provider remains
selected but unresolved until that exact ID returns or the committed catalog
selects another ID. Borrowed memory contexts share this directory and
selection. The per-service native catalog identity owns the opaque filesystem
path bytes and refuses a different catalog (validation does not claim it).
Generation admission and readiness consume the narrow, value-only
`GenerationBindingPort`; the general Memory directory no longer reaches
through that port to SQLite repository or catalog objects. The provider
observes the committed head and its provider together with one catalog
query, and observes the repository identity and backend readiness under
its generation boundary. SQLite-specific migration operations remain in
the separate extended port. A failed registration observation or final
catalog claim withdraws the candidate's exact registration.
Native generation adoption (directory ABI 4) has a single exact in-flight
binding ticket. It holds the admitted provider generation's work gate,
checks the original committed catalog facts before invoking the provider,
and settles only the same operation after observing its returned catalog,
repository identity **and actual backend readiness**. A successful
callback with an unready backend, changed catalog or mismatched repository
has its own refusal and cannot publish the selection. A stale/replaced
provider cannot start a callback, and an active provider cannot withdraw.
The Python adapter releases its payload-association lock before provider
I/O and does not replay provider effects upon missing receipts.
Concrete SQLite catalog transactions, repository access and L3 callbacks
remain with the provider; the directory does not implement them.

The independent native `memory inspect` / `memory providers` cold
commands use a separate read-only SQLite-provider inventory adapter, not
the generic L3 directory. It captures the committed binding, holds the
existing generation reader lease and reads the provider's established
counts, recent failed embeddings and public migration facts. No provider
is mounted, no embedding network request is made, and no generation
mutation is admitted. The configured embedding identity is reported
separately from actual backend readiness. The selected resident L3
provider and live maintenance interface remain their own owner
contracts.

The selected Native Review store also binds coordinator ABI 1. Actual
stage, pending selection/resume, candidate decisions, submission admission,
provider receipt reconciliation and durable settlement enter one C++
operation owner via Portal. The old Python transaction/state-policy
orchestration remains only in the portable store path. The scoped provider
facet carries receipt lookup, original-source verification and the existing
source-aware atomic commit port. It does not decide approval, replay or
transaction ordering. The same generated operation/transaction and review
state relations govern the standalone coordinator. The independent local
human runtime still needs its authenticated review ingress and provider
composition; the transitional Python facade is not that composition.

Memory Review's native request-batch contract (ABI 5) owns the accepted
provider rows, exact legacy digest, source-verification requirement and
typed source-reference list. Source dependency *presence*, including a
null or empty value, requires the original producer's validation. Opaque
source values are retained losslessly and do not become policy fields.
Invalid reference-list types refuse rather than silently dropping references.

Review consumes only the selected provider's explicit `L3ReviewProviderPort`:
receipt lookup and source-aware atomic batch commit. The provider owns its
generation and repository write boundary, including the tombstone check.
Receipt lookup refuses a busy generation instead of blocking while holding
the review catalog transaction. A missing port is an explicit unsupported
capability; the facade never reaches through to a provider's repository or
submits via an unguarded commit call. The existing SQLite provider retains
its durable records and independent receipt digest; its projection and
generation lifecycle remain provider-owned. The legacy Python provider
facade remains until its own contract is replaced.

Exposes:
- `MemoryQuery`
- `MemoryPack`
- `MemoryService`
- `MemoryCompactResult`
- `L3ProviderPort`

`MemoryCompactRequest` is a retained tombstone for the retired whole-source
compaction interface. Current compaction captures LEFT history through
`HistoryRoot` and preserves RIGHT history.

HistoryRoot receives one cut/incarnation and compact-lane owner factory.
The legacy and native owners share the same payload/metadata publication
boundary. The native wheel selects declared cut/run and payload capabilities
at composition. For explicit differential runs, bootstrap can select the C++
authority (`PAL_NATIVE_HISTORY_CUT_PILOT=1`). The optional
`PAL_NATIVE_HISTORY_PAYLOAD_PILOT=1` selects native cut/run authority and a
native typed L1 base-record and streaming-round owner. Python uses weak
immutable record/draft views, not a second owning table or round map.
For admitted native-direct prompt requests, settled selection exposes
immutable projection pins and detached visibility facts. Ordinary assembly
does not construct settled Python records; explicit compatibility readers
can materialize the exact selected record or projected L. Native submission
proofs capture and validate only the physical advancing R spans, with the existing cut reservation publishing their accepted
target. Explicit promotion planning also uses native protocol facts.
New authored prompt context candidates still enter through the facade.
Native history owns their digest/revision, event, preamble, checklist and
visibility decisions, and publishes typed records without round-tripping
history payloads through Python. After a compact install, the ordinary
native-direct request can publish a standalone seed from its original
record token. The table caches separate immutable budget and wire views.
The compiler keeps the compatibility projection for text anchored to a
user message, a seed inside a mixed record, or leading history instructions
that must precede the seed.
Native record actions also own discard, conversation-reply metadata and
turn closure, including exact predecessor rollback proofs. The native
resident effect consumes the terminal receipt directly; the old public
L1-returning APIs remain compatibility readers. Incomplete closure
delegates revoked replay-call repair to the shape image; no native
history payload round-trips through Python.
The facade still coordinates compact candidates, continuity placement and
visibility policy. When native mapped resident persistence is also selected, the table
exports revision-tagged changed turn values and explicit result-reference
metadata rather than reconstructing Python L1 records for every checkpoint.
The storage owner validates its independent commit cursor. The Python
snapshot coordinator still captures other module facts.
The native owner
arbitrates run admission, READY candidate identity and terminal phase,
and publishes the winning run and cut together. The facade reads those
receipts rather than assigning phases. Borrowed contexts receive an
independent owner. Ownership listeners observe the published run, cut
and payload together. Table replacements, checkpoint restore and borrowed
contexts preserve the selected table backend. A cold restore prepares a
detached table, cut owner and metadata owner before touching the live
service. Mapped native startup detaches bounded MessagePack history records from
the admitted journal envelope. The module DTO excludes L1. Original
reference inspection and private table preparation consume the native
records without Python message construction or per-turn JSON; the saved
root and module metadata remain scoped values.
A saved cut is restored on that candidate, or an older payload
without a cut is promoted there. The installation boundary only publishes
the prepared owners and facade containers; a cut-owner refusal in prepare
leaves the previous history intact.


Memory candidate normalization is a pure Native data contract in the full
Native profile. It owns candidate field validation, ordered topic
deduplication, cap and diagnostics, not review decisions or authorization.
The Native compact validator returns the complete normalized checkpoint
payload, including candidates, diagnostics and retained snapshot references;
Python does not reconstruct these fields. The Native MemoryReview facade
uses the same normalizer via Portal. The language edge accepts JSON
values only (no implicit tuple-to-array or key coercion). The portable
normalizer remains an independent comparison implementation.

Native review persistence uses one dedicated FF SQLite owner lane and the
existing `memory_reviews` table. Its typed transaction ticket is the sole
authority for read/list/insert/update/commit/rollback. The Portal boundary
joins its exact local storage receipt with the interpreter released; the
review facade retains its existing synchronous domain contract and does
not open Python SQLite connections for this table. A failed or unknown
commit preserves its explicit extent; an unproven cleanup poisons the
store rather than admitting another transaction. The existing catalog
transaction semantics also serialize with portable/other catalog writers.
The native store also issues a separate exclusive operation ticket. It
holds across the first and second SQLite transactions and the existing
authorized provider receipt. The facade no longer owns an RLock: a
concurrent native operation or close receives an explicit busy refusal.
Each transaction has a monotonic sequence within its operation and its
own globally increasing ticket. Lost admission receipts can inspect only
their exact request correlation or operation/sequence; a stale receipt
cannot release another operation or settle its transaction. No provider
callback is replayed during recovery. Portable review retains its
serialized operation context as the independent comparison path.
The resident Memory quiesce/shutdown joins the review store owner.

Native review state uses a detached typed reducer on the durable review
record. It creates normalized drafts, compares the channel-neutral owner
identity facts, validates revision, applies the edit and decision,
clears stale authorization, and publishes the authorized/completed/failed
state using its Jacquard phase relation. Pending selection consumes the
durable listing order and normalized owner facts. Accepted requests are
projected natively, including source Task precedence, scope, stable
mutation identity, STAR fields and edited provenance; skipped/pending
drafts never enter the provider batch. ReviewState ABI v4 returns the
detached projected request batch and its Native-computed SHA-256 digest
in one typed receipt. The canonical encoder shares the existing lossless
JSON lexical parser and matches the original compact sorted-key
ensure_ascii=False byte contract, including Unicode and finite binary64
number spelling. The provider-facing dataclasses remain unchanged;
the provider independently retains its original digest verification.
The facade no longer re-encodes the provider batch for submission or
reconciliation. The Native submission gate checks the exact supplied
digest and authorized phase. Review source metadata and the provider's
detached result record are retained as validated raw JSON lexemes outside
the strict typed numeric domain. The review owner reads only its actual
source policy fields (Task identity, source kind and normalization
diagnostics) and typed result counts/flags; opaque source values remain
bound by the exact request digest and the existing external source
verification, not by an unrelated numeric admission check. They do not
enter model admission. Wide integer source facts and
provider receipt metadata remain lossless across every review transition
and hashing. All nested duplicate keys, malformed JSON, invalid authority
fields and out-of-domain typed numbers still refuse. Native also decides
whether a durable provider receipt
can be consulted, matches the original provider identity, checks the exact
request hash, and settles the recovered result without replaying the
provider. Review card text, candidate selection, final-review buttons,
revision-bound action arguments and edit fields are projected in C++;
the facade attaches the existing human reply route and control envelopes.
External diagnostic redaction remains at the provider boundary. Actual
provider mutation, receipt I/O, source verification, forgetting, and
storage transaction coordination retain their existing callbacks and
authorization boundaries.

Interaction rule:
- Pal and Bunshin instantiate the same `MemoryService` behavior and
  `MemoryPromptFragmentProvider`
- L1 is the complete working-set truth for the current logical process.
  Explicit L3 recall delivers hits to the caller. The default prompt provider
  omits duplicate recall text. Only portable Pal supplies an L2 working set
  to consumers of the memory pack.
- L1 accepts only closed tool protocol: every assistant tool-call batch must
  contain exactly its matching results in the same transcript. Orphan,
  incomplete, and late unmatched results are rejected before they enter L1
- L1 preserves accepted reasoning and native provider continuation in IR through
  turn closure and restart. Recovery repairs unmatched/duplicate tool protocol
  and incomplete streams without inventing outcomes. Explicit LEFT compaction
  replaces captured history with a text seed or an opaque native window. Native
  capture may include a completed RIGHT prefix without moving the live cut before
  commit; the uncaptured RIGHT suffix remains intact.
- Streaming assistant messages remain response drafts until a terminal response
  is accepted. Interrupt/abort and restart recovery move an unfinished response
  intact into private `discarded_assistant_drafts` diagnostics; they never mark
  its native replay complete. Previously accepted rounds and tool results stay
  verbatim. Recovery also recognizes the old interrupted, unsigned reasoning-only
  draft with an explicit empty item-commit ledger. Removing a recovered draft
  from LEFT translates the cut by message identity and advances its generation;
  unchanged prefixes retain their original cut identity.
- Memory exposes one runtime-state port. Native resident snapshots contain L1
  and its cut, epoch and receipts. Portable Pal also saves L2, top-of-mind and
  heat. On native restore, older projection fields are validated and discarded.
  Explicit writes to L2 are refused on runtimes without the store.
- Resident recovery saves accepted L submissions and completed rounds through
  an encrypted baseline/journal. SIGINT/SIGTERM quiesces and writes a full atomic
  checkpoint without a model call. Startup restores working state before
  endpoints start; unfinished execution becomes interrupted context and is not
  replayed. This is boundary-driven persistence, not timer-driven compaction
- A native resident with declared v2 and asynchronous storage capabilities
  selects the v2 journal for new roots or existing v2 roots. Legacy-only
  roots retain their existing format until an explicit offline import.
  `PAL_NATIVE_PERSISTENCE_PILOT=1` selects the same v2 journal for differential
  runs. The authenticated mmap journal uses a native FF storage owner, OpenSSL record
  encryption, MessagePack typed deltas, atomic authenticated head and one
  writer fence. The current portable backend reads/writes the same format.
  Legacy roots require explicit offline import; v2 recovery never falls
  back to stale legacy files. See `experiments/native_core/persistence/README.md`.
  Native history-token deltas use the storage owner's independent revision
  cursor; other module state still arrives through the snapshot coordinator.
- Startup accepts older schemas only when every state port declares them readable
  and the saved contract hash matches the recorded module schemas and resident
  identity. Successful restore rebases to current schemas before normal writes;
  a failed restore preserves the recovery point and blocks compact explicitly.
- Compact/reset archive only dialogue removed from L1 into credential-redacted
  daily JSONL under `data/conversation-history/`, by message date in Pal's timezone.
  Startup, shutdown and midnight do not archive active working dialogue.
  Searchable text excludes reasoning/native replay and does not replace recovery
- Core runs compaction. Memory stages the archive and publishes the L1 seed
  against the captured cut. The native Responses path passes a detached output
  handle straight to history. Text checkpoints and extension decorators can
  still exchange a summary entry. The native resident owns no L2 cache.

Dreaming enters maintenance silently after idle admission. Failures retain the
existing run report and private diagnostic log, then request an idempotent silent
once proactive handoff through the scheduler port. The call runs outside
the catalogue transaction. Only a receipt naming this run's expected task
can mark the reminder scheduled. A late result cannot replace a newer
report, and an unavailable scheduler leaves the reminder pending. Notification transport is not a precondition
for sleep. The handoff uses the Proactive scheduler and Bunshin, with a durable result
appended to L1 on the next ordinary resident turn; see
[Dreaming](../../../docs/pal_memory_dreaming.md).

Dreaming is a first-party optional plugin dependent on `sqlite_vec_l3`. PluginHost
owns startup, shutdown and provider-generation replacement; Bootstrap does not
probe backend internals. Dreaming owns its cron timer and failure handoff prompt,
while Core supplies generic timers and maintenance admission. Memory backend
configuration operations are registered by Memory itself through the common RPC
operation registry.

The Native catalogue initializer consumes the packaged schema and binding
backfill resources as compiled C++ constants. It creates/reconciles the
catalogue in one SQLite transaction and returns its admitted published
head (or explicit absence). The portable owner consumes the same SQL
resources independently. Existing generation migration/attachment reuses
the native receipt rather than reading head through Python. On first
startup, the same admitted generation owner streams the fixed legacy
content tables from a read-only SQLite snapshot into the unpublished
candidate, supplies schema defaults and compares the copied values before
commit. The provider prepares its schema and rebuilds its lexical index;
Native then verifies embedding provenance, integrity-checks the candidate,
clears its change log, checkpoints and fsyncs it before publishing the
catalogue head, provider binding and migration source in one transaction.
Unknown embedding provenance still discards vectors and metadata, not
canonical content. A catalogue without a head and without an orphan fence
is an explicit resumable first-start condition, not a portable fallback.
Separate candidate and catalogue extents identify failures before or after
either commit. The existing initialization lock covers the whole sequence;
the native operations also refuse a published head or a busy candidate.
The provider-specific schema/index preparation and later generation swap
remain separate ownership boundaries.
The same admitted catalogue service now owns head/provider observation,
freeze/retire/publish flags, generation provider and profile lookup,
indexing-pending observation, and the one-time generation profile claim.
The head and binding are observed in one SQL statement; profile JSON is
decoded only for profile operations, not unrelated generation queries.
Profile claim uses a native writer transaction with an exact empty-profile
precondition, verifies the resulting row and returns its actual profile
with a separate commit extent. Missing private bindings retain their
existing absent/default semantics. Native queries do not create catalogue
files. These synchronous cold storage calls release the GIL and allow
a bounded 250 ms SQLite admission wait for transient WAL/lock contention;
after acquiring a writer transaction the wait is disabled. An occupied
writer or invalid persisted profile refuses instead of falling back to
Python. The legacy storage and provider-specific
repository retain their independent implementations.

During Native maintenance the repository retains one unique C++ writer
fence token, with the existing reader/writer file lease and generated
Jacquard token lifecycle. Its methods run under the repository's existing
exclusive facade boundary and may be called sequentially by different
worker threads. The token outlives a closed old repository during a
provider rebind. Native acquisition commits the actual guard closure
before publishing the exact catalogue marker. A definitely rolled-back
marker transaction can compensate the guard only while the writer lease
and source head are still admitted. Uncertain commits leave recovery
evidence, not an implicit thaw. Native release reobserves the exact
marker and retired status; it restores only a non-retired guard before
clearing the marker. Failed release reports both durable extents and
abandons the physical lease, allowing explicit recovery. Destroying an
unreleased token closes leases without changing durable state.
On Native startup, built-in SQLite L3 attachment and maintenance recovery,
abandoned generation fence recovery uses the same admitted C++/Portal operation. It takes the
existing nonblocking writer lock, revalidates the generation under the
catalogue write transaction, restores a non-retired generation's guard
before clearing its marker, and publishes separate guard/catalogue
commit extents. A lost or rejected clear preserves the marker for
explicit retry. Missing database files, malformed guards, extra trigger
effects and a running maintenance owner refuse; no database is created
by this operation. On legacy startup the independent Python storage
implementation remains authoritative.

Backend changes use Memory-owned generation migration and catalog CAS, with
transactional change capture, a final write fence, stable references and deferred
indexing. On the Native adapter the durable swap job store owns the generated
Jacquard phase relation, runtime guards, job schema/reservation/capture of
persisted progress and the atomic catalogue publication. Existing-schema
admission and pending-job observation are read-only snapshots. A job cannot
replace its phase through a plain progress save. Native publication checks
the exact persisted ready job, source head, physical source fence/cursor and
unpublished private candidate while holding the candidate's existing ownership
locks; archive rows, retired/current generation identities, binding/settings,
Dreaming receipt and committed job phase settle in one database transaction.
The Native generation data owner performs the actual SQLite backup and
source cursor observation in one read snapshot; reserve-snapshot reports
the catalogue reservation and candidate commit separately. Delta replay
holds the candidate writer exclusion, copies only changed keys from a
consistent source snapshot using fixed table/column contracts and verifies
the copied row values before commit. It refuses unknown change-log tables
and rolls back the entire replay on failure. A streaming SHA-256 proof
preserves the existing portable compact-JSON scalar representation and
physical column/key order; no JSON row list is materialized in Python.
Private Dreaming workspace recapture and offline source export use the
same backup owner with an explicit source.sqlite3 destination, preserving
the replacement behavior of that private workspace without overwriting a
registered generation or an alias of the source. The provider still
performs embedding/lexical work; Native sealing uses the same locked
guard/integrity/embedding-space validation, WAL checkpoint and fsync
implementation as first publication. It clears change-log rows only for
a private generation and rolls them back if verification fails. The
portable store retains its independent oracle. Offline embedding-only
publication also uses the Native catalogue: it takes the existing source
writer fence, excludes the private candidate, rechecks the exact registered
head and embedding profile, proves canonical content/revision/receipt
equality, seals the candidate and commits the generation/binding CAS.
Confirmed non-publication settles the original source fence; committed
publication leaves the retired source guard closed. Unknown publication
and incomplete fence cleanup preserve recovery evidence. The receipt
separately reports the candidate seal, catalogue extent and acquire/
release outcomes. The offline CLI retains its selected storage owner
through planning, publication and resume; provider-specific vector creation
and self-retrieval checks remain the provider facet. No invocation or
external provider authority is added.
 Provider identities are qualified by the L3 domain and validated before
module publication. Plugin cleanup preserves the committed selection. Dreaming and
backend migration share `GenerationMaintenance`, the production generation reducer,
and the single `SwapStore.publish` transaction. Semantic review may transform a
candidate; pure backend changes preserve canonical content. Backend changes notify
the last user route before sleep, await delivery, and fail before publication if
that delivery fails. The CLI announces sleep before requesting the change. Scheduled
Dreaming remains silent. Committed generations must mount before ordinary ingress
reopens, including recovery after a lost acknowledgement. Index recovery cannot
release a maintenance admission whose source writer is still held. Every admission
also has an opaque Core token: both original cleanup and recovery release that
captured token, so they cannot clear a subsequent owner's maintenance barrier.
Wake requires a fully initialized backend binding and the matching runtime
selector, not just a repository with the current generation id. Failed closes
remain owned by the backend until a later bind or shutdown succeeds. Pausing a
migration joins its worker and durably records the pause even when its caller
is cancelled. Candidate ownership is recorded before copying files, so failed
construction remains collectible under the existing retention policy.

Bunshin workflows hold durable generation references. Roles, retries and recovery
borrow that database read-only and reconstruct its declared embedding configuration;
there are no per-workflow or per-role database copies. Main-session writes within
that same generation remain visible. After swap, retired generations reject writes
and remain alive until logical references and actual reader leases drain. In the
Native catalogue, durable workflow pins and managed-owner insertion use one
transaction and the generated GenerationPinPhase relation. Released pins never
reacquire; a repeated live pin keeps its original generation. The host-only
read-lease token owns the actual shared reader lock and two query-only SQLite
handles, which retain the WAL sidecars without retaining a transaction or
snapshot. The independent reader process and its existing access boundary are
unchanged. Native collection keeps the two newest published generations,
current head, active swap references, an outstanding fence marker, live pins
and physical reader/writer leases. It uses a fixed, microsecond-precise UTC
cutoff, bounded lock admission, descriptor-relative local removal and a
catalogue transaction. Physical removals, partial removal and committed
collection markers are separate receipts; a failed marker commit is never
reported as a successful collection. Retry can reconcile an already absent
directory. The portable catalogue remains the independent oracle.
Bunshin reconciles terminal and interrupted registrations independently of
Dreaming. Global forget tombstones remain authoritative. The Native revision
archive owner reads the registered generation's actual pending revisions
under a reader lease. The lexical adapter returns only tokenized text for
the exact revision rows; flush, archive search and swap publication validate
that input against a new native snapshot. Normal archive insertion and swap
publication share the same transactional archive/FTS implementation.
Historical selection, pending/archived identity deduplication, FTS ordering,
limit handling and tombstone filtering are Native operations; the provider's
existing Jieba tokenizer and outward document DTO remain adapter concerns.
The forgetting transaction computes replacement ancestry across pending and
archived revisions, marks tombstones and verifies removal from archive/FTS
and Dreaming indexes; it also invalidates affected review states through
the generated ReviewStatePhase relation and retains only the existing
aggregate Dreaming report fields. A failed transaction never admits partial
catalogue changes. Physical provider-content cleanup remains separate, after
the tombstone commit, so old or partially cleaned generations cannot expose
forgotten content. See [managed swap](../../../docs/pal_memory_swap.md).

Explicitly cancelled migration jobs remain durably paused until resumed. Recovery
retires superseded jobs before resolving their former backend. Memory's shared
worker join drains repeated cancellation for migration, CLI and Dreaming work;
candidate acquisition and final cleanup retain ownership until those workers exit.

Each generation pins one full embedding profile and one vector dimension. Reload
or runtime configuration drift cannot retarget its vectors. Mismatched or unknown
provenance exposes basic reads until a private-generation migration completes;
response and repository guards reject cross-model or cross-dimension results.
With the host stopped, `pal setup --upgrade --runtime-root <dir>` detects legacy
vectors without recorded provenance and rebuilds them using the configured model.
Rerun the upgrade to resume an interrupted rebuild. Publication preserves the
source generation and existing reader pins. A model change still uses the explicit
embedding migration command.
Offline Ollama migrations pin the configured primary's model digest in their
journal. Each batch and verification query checks the serving endpoint against
the pin so a fallback or retry cannot substitute a different model artifact.
Dreaming publication and recovery rebind through the backend generation port;
the backend reloads embedding identity and catalog-owned indexing state together.
Vector inserts/updates maintain their native search entry in the write transaction.
Retirement removes native entries in the correction/merge transaction while
retaining original vectors for history. Index failures roll back those writes;
read-only readers do not depend on a later writer query to repair membership.

For a certified native accepted tool batch the context publication port
accepts authored context bodies and the exact detached response pin.
Native L1 verifies the committed result order and constructs the user-role
messages, immutable source identities and artifact references itself.
The existing prepare/publish checks preserve idempotence and refusal;
Python tool authors retain only their own content/metadata contracts.

Compact snapshots on the native table bind their diagnostic stamp/cut to
an immutable span pin. Validation proves unchanged L on the native owner;
unchanged sealed bases are never rehashed, and a replaced intra-turn base
compares exactly its selected prefix. Capture selects only L records and
retires both payload and proof on completion/reset. The portable stamp
also includes instruction scope.

After daily history layout adoption, new native archive batches use the
versioned archive task contract. Only a durably committed outbox
predecessor is admitted. Native binds its authenticated bytes, validates
ordered date partitions, durably binds the immutable range plan, joins
publication/cursor receipts and retires the task in one constexpr FF
pipeline under the outbox directory fence. Failed publication leaves the
same task pending; rejoining its recorded byte ranges does not scan or
deduplicate historical messages. Existing pre-task ledger records retain
their explicit compatibility path. The Python adapter still prepares
date partitions and carries the checkpoint admission receipt.

For a new versioned task, the language adapter now supplies only the
date of each row and freshly validated boundaries (no boundaries on
retry). Native extracts canonical row spans directly from the
authenticated predecessor, checks their identities/source and stable
group order, authors the header and digest once, and persists the typed
plan through the same receipt pipeline. A retry consumes the native
plan's original boundary and recorded-at value and proves the
reconstructed bytes before publication. Existing unmarked tasks still
use their explicit older codec. Calendar conversion and cold validation
of externally changed daily files remain at the adapter boundary.

Native reconciliation also owns the complete authenticated inventory and
checkpoint classification. Its detached plan supplies only identity,
state, mode, date timestamps, and the authenticated record digest for
normal publication. A cold compatibility/late-cancellation entry alone
carries its body to the existing adapter. Before date preparation, the
native promotion operation reauthenticates the predecessor, checks the
saved checkpoint facts and generated Prepared-to-Committed relation,
and durably replaces only the state field. The exact revised digest
binds the subsequent task or retirement. A stale predecessor or an
invalid inventory cannot authorize an effect. Calendar conversion and
old-file cold checks continue to be explicit adapter work.

The selected ledger also owns staging and reset-target assignment.
Staging accepts authored canonical JSON once, refuses caller-owned
publication fields, chooses the version from the actual layout marker,
and assigns Prepared under the native outbox fence. Repeated staging
checks the canonical authored fields and rejoins the directory receipt
without rewriting the ciphertext. A reset target update authenticates
and edits only its field; a committed target can be rejoined but not
replaced. No Python read/compare/write round trip is required.

Normal calendar publication now crosses Portal with only the date per
authenticated row. Native checks the adopted layout and derives the
unique daily boundaries itself. A matching durable cursor is the warm
proof; an unknown or externally changed file is validated as UTF-8
JSONL in bounded input chunks, without a message fingerprint table.
The validator shares the outbox's structural JSON grammar, preserves
opaque numbers, and refuses invalid headers, unhashable identities or
an incomplete tail. The original plan is used on retry without probing
or adopting a fresh boundary. Old unmarked range tasks retain their
explicit compatibility codec.


Normal archive publication now crosses Portal with only the operation ID
and exact authenticated predecessor digest. Native derives the calendar
from the ledger's actual timezone and timestamps using the pinned
system-IANA CCTZ library, then authors the UTC recorded-at clock itself.
Naive or invalid historical timestamps remain undated; unknown timezone
or unrepresentable civil conversion refuses the task. The normal path
does not decode timestamps in Python or instantiate a Python ZoneInfo
for the task's timezone. The old reader, migration and late-cancellation
compatibility paths retain their separate date adapter.

The native archive and mapped journal now share the native deployment
master-key resolver. Their Portal owners receive the root and mode,
not key bytes. The existing disk key and encrypted records remain
compatible with Python; missing key with resident/archival evidence
refuses, and first-use races rejoin the one atomic hard-link winner.


The native frozen archive and same-capture checkpoint row receipts
(`HISTORY_FROZEN_ARCHIVE_ENABLED=2`,
`HISTORY_ARCHIVE_CHECKPOINT_ENABLED=7`) now contain preview-masked,
credential-redacted rows. A first-occurrence identity in a single
capture is selected before producing its row body; this is not a
historical archive dedup index. Canonical nonempty string timestamps
are stably ordered at the native owner, while the historical
non-string timestamp comparison contract retains its explicit portable
edge. Old unmasked receipt versions refuse at binding rather than
shipping raw text to a new fallback redactor. The encrypted checkpoint
and its reference facts remain unchanged even if the searchable
projection refuses.

The compact reference on the selected native archive path is prepared
from the exact immutable native L pin. Native code folds the day ranges
and UTC extrema and authors the canonical prepared batch. Portal
returns only the public range header and an opaque owned preparation;
the Python façade has no row list on this path. The native outbox joins
the existing durable stage receipt with the same authored bytes,
including after a not-applied stage failure. An explicit historical
non-string timestamp comparison remains in the portable path; other
preparation errors are not routed there. Native publication still
derives its calendar from authenticated ledger rows. The native
archive reference capability is version 1 and the outbox ABI is 10.

The selected reset archive is now captured together with the complete
native recovery bytes and their result-snapshot references. Native
authors the canonical reset batch and returns the same opaque stage
capsule type as compact. The existing durable stage receipt precedes
reset; a failed stage leaves the old history intact. No calendar
preview or Python searchable row materialization is needed on the
ordinary reset path. Historical non-string ordering still has its
explicit legacy receipt, and the portable recovery rollback snapshot
remains at the existing coordinator boundary. Native history bindings
require `HISTORY_RESET_ARCHIVE_ENABLED=1`.

Reset recovery receipt v2 retains the complete checkpoint bytes and
cursor inside a detached native capsule. The ordinary reset and stage
refusal need only the small reference receipt and no old Python L1
materialization. Only definite rollback calls the cold recovery
reader; a failed uncertain-receipt read conservatively retains the
old references and does not speculate. The existing portable restore
normalization still receives the explicitly materialized copy on
that cold path. Native capture encoding remains in C++; the native
binding requires `HISTORY_RESET_ARCHIVE_ENABLED=2`.

Reset recovery receipt v3 retains immutable native message-series
pins and detached turn headers rather than eagerly encoding the
complete recovery buffer. Each row's exact MessagePack extent
and reference facts are validated before reset with the existing
encoder, but packed bytes are allocated only for explicit cold
rollback. The archive is projected from these same pinned records.
Cold read emits the same complete checkpoint bytes into a reserved
buffer, without constructing a full intermediate checkpoint DOM.
The 256 MiB transfer limit and portable cold recovery semantics
are unchanged.

Native history checkpoint payloads use an opaque immutable Portal
capsule (`HISTORY_CHECKPOINT_PIN_ENABLED=1`). Ordinary and archive
checkpoint receipts retain the native pin with cursor/reference facts;
journal admission copies that immutable value into an owning native
storage command rather than round-tripping through Python bytes.
Only explicit cold portable restore or diagnostics materialize the
payload as bytes. Retrying a capture and durable cursor acknowledgement
retain their existing semantics; the on-disk format is unchanged.

Native checkpoint capture streams changed records into a bounded
MessagePack buffer, with the fixed cursor envelope authored from typed
index facts directly. The old canonical per-row encoder and exact
cursor semantics remain; no complete changed-record DOM is constructed.
The same bounded writer is used for explicit cold reset recovery.

The Native Journal distinguishes ordinary durable reads from resident
recovery reads (`PERSISTENCE_RECOVERY_VIEW_ENABLED=1`). Recovery marks
saved active turns interrupted in the detached view on the storage
owner, preserving original indexed records and every message value.
Only the explicit recovery/rebase transaction may persist that view.
Python startup does not deep-copy the history to mark interruption.

Selected native history checkpoint admission uses
`PERSISTENCE_TYPED_SHELL_ENABLED=1`: the coordinator hands off a typed
identity and scoped module payload values instead of assembling and
packing a complete Python snapshot dictionary. The FF journal owner
authors the established envelope, checks aggregate bounds, and joins
the native history capture and typed memory metadata in the existing
durable transaction. Portable snapshot/reset DTOs remain explicit.

### Resident metadata ledger

Native bootstrap binds a single resident-thread-affine
`MemoryMetadataOwner` for the context epoch, detached compaction
receipts and recorded handoff identifiers. These are passive metadata
values; this owner neither dispatches work nor grants execution rights.
The Python memory service retains its attribute-based value facade,
but native mode no longer retains a parallel mutable dictionary or set.
The version 2 capability submits scoped epoch, receipt replace/merge/
erase, and identifier-set replace/union/subtract commands to the live
native owner. The owner validates each complete incoming batch before
publication, preserves unrelated fields, and returns a typed status.
Ordinary edits do not export or replace the full ledger in Python.
The version 3 owner accepts the packed checkpoint metadata directly
into a separate native candidate during prepare. The same schema
decoder and typed owner validation run before publication, including
validation of retired projection values. No Python receipt DTOs or
second typed replace command are needed. A failed candidate leaves
the live ledger unchanged; installation transfers the candidate
together with the other prepared memory values. The checkpoint schema
is unchanged.

The version 4 owner also captures committed ledger facts directly
as an immutable native write value, joined to the existing typed
history cut facts. The Portal adapter holds a detached owning
capsule; the journal receives its own value, never a reference into
the live ledger. A new ledger mutation cannot affect an earlier
capture or a retry of that captured value. The explicit portable
snapshot reader still uses the same schema writer. Normal native
checkpoint and archive writes never export the metadata ledger and
rebuild a Python record DTO.

The version 5 native recovery envelope detaches both L1 records and
memory metadata before converting the remaining module shell to
Python. The small cut descriptor belongs to the history owner; the
metadata owner accepts the detached packed ledger exactly once,
rejecting embedded L1 or a second history root. The ordinary startup
does not decode or re-encode this ledger at the Python boundary.
Unknown fields and retired projection validation remain explicit
native restore refusals; the durable format and publication order
are unchanged.

The portable composition uses the separate portable metadata store.
Native mode requires the versioned owner contract instead of falling
back. No new lifecycle state machine, thread sharing or background I/O
is required for this synchronous resident-affine value owner.

TODO (after module migration): measure the cost of the remaining
detached scalar/status reads and native owning-value copies. Do not
maintain a second mutable facade cache for this.

Native read-only model-control capture now uses the exact preserved
settled selection and native continuity seed projection. The Python
facade only converts the typed receipt and carries the detached cold
reader; it does not construct the summary or scan the frozen history
to decide seed placement. A query does not attach or repair a missing
HistoryRoot; the original cut is zero until the real owner publishes
one. Ordinary prompt generation retains its original L/R policy.
Legacy unfrozen text summary placement is now a detached control
adjustment as well: explicit or virtual anchors and standalone
insertion after leading instructions require no History mutation.
Only the affected sealed batch changes, and the original selection
remains available to explicit readers.

Native History streaming also owns the first-observed conversation
timestamp ledger. A streamed delta, terminal pin or converted message
is stamped by the actual native turn table during its update, using
the published turn's tracking flag. Python does not maintain a second
turn-id or timestamp map in native mode. Compact/whole replacement
retires dead stamp keys with the table publication. The legacy backend
retains its independent clock/cache implementation for differential
verification; local timestamps remain owner-only and never influence
model admission.

### Default Native history admission

Native-profile bootstrap binds the cut factory, payload factory, initial
L1 store and checkpoint metadata codec before memory storage recovery or
migration. In the default Native profile, missing cut/payload support or
required passive history projection/archive/compact contracts is a cold
startup refusal, not a Python L1 selection. Explicit experimental pilot
profiles retain their declared selection. Future detached tables keep the
free readers and constructor identities bound at startup. Review-state,
review-store and L3 directory/catalog factories are also bound at cold
composition; the provider's own business callbacks, access policy and
storage transactions remain unchanged. This is not independent Native
MemoryService orchestration or production release acceptance.

Native persistence cold binding retains the exact manifest transaction,
archive planner/range/outbox, reply stream, and journal declarations.
An unmigrated legacy-only journal requires explicit offline migration
in default Native mode. Actual async journal construction checks the
required data/receipt methods and joins a failed admission; its factory
is not rediscovered after provisioning. The explicit legacy and pilot
paths remain separate; default Native does not choose a portable
journal at RuntimeApp construction.

#### Offline embedding configuration publication

The Native offline storage capability includes
`MEMORY_EMBEDDING_CONFIGURATION_ENABLED=1`. The migration plans its exact
target configuration digest before creating a candidate, and after
generation publication uses the same typed Portal transaction to compare
the existing digest, validate the replacement TOML and durably publish it.
The receipt distinguishes not applied, committed and unknown extent;
resume acknowledges an already committed target without rewriting it.
The original portable editor remains the legacy oracle. No configuration
write occurs during the standalone advisory embedding plan. The enclosing
offline migration still owns its journal and provider index verification.

The Native offline storage capability also requires
`MEMORY_EMBEDDING_JOURNAL_ENABLED=1`. The actual migration reads,
recovers, starts and advances the durable journal through the
`NativeEmbeddingJournal` Portal adapter. It retains the legacy head,
per-run audit mirror and before-configuration backup paths. The provider
facet still performs its own index refresh and self-retrieval, and the
Python orchestration proposes declared events with their effect receipts.
The C++ journal validates the generated phase relation, exact predecessor
digest, immutable run/candidate fields and actual publication/configuration
facts before committing. A mirror failure after head commit is explicit;
resume repairs the mirror rather than resubmitting an uncertain write.

`MEMORY_EMBEDDING_RESUME_ENABLED=2` admits the complete Native migration
and resume coordinator. The actual offline migration/upgrade hands it one bounded
SQLiteVec embedding facet. The facet prepares and refreshes its own
indexes, performs its provider-specific pinned model identity/retrieval
operations and closes its repository; Native owns candidate allocation,
inventory-driven progress, vector/data verification, catalogue
publication, configuration settlement and the durable phase decisions.
The portable Python resume implementation is no longer callable with an
admitted Native storage owner. No new public tool or provider transport
is introduced.


The Native declaration owner reads the exact patch file, validates
its strict settings and provider URL policy, renders the exact proposed
config, creates the run identity and commits the initial journal under
the same storage lease. It also owns generation/monolithic legacy
embedding provenance detection and the explicit no-work upgrade
outcome. The standalone advisory planner and the active migration use
the same libcurl URL parser (which makes no network request); a build
without that parser refuses URL edits rather than using a Python
fallback. The provider receives the resolved nine embedding
configuration values, not a second read of runtime config. The
`pal memory` maintenance CLI and the Memory portion of `pal setup
--upgrade` select the same offline storage owner before mutation.

The native swap-store ABI 4 owns the durable pause, launch admission and index continuation transactions. The
selected manager joins the exact worker and retains its pause-launch
guard until the native receipt arrives; the portable implementation
remains separate. Pause re-reads the exact row in a writer transaction,
leaves terminal phases unchanged, refuses foreign Dreaming ownership,
and modifies only paused/error and the row timestamp while retaining
opaque job JSON number lexemes. It does not change the generation head,
provider binding or job phase. The independent resident's human
swap-cancel path uses the same operation under its scoped catalogue
lease; it admits only the inactive local job while idle.

The selected migration manager prepares launch in the Native store before
opening providers. The transaction ignores terminal and automatically
paused jobs, and supersedes stale work using the observed generation head.
For runnable jobs it returns a detached exact job-row/head observation,
not an independent worker reservation. After retaining the provider
modules, the manager claims launch using the actual target identity and
embedding profile. Native rechecks that observation in a writer
transaction and clears pause/error only on an admitted explicit resume.
The existing manager still owns the single-worker lifecycle and provider
retention; the independent resident does not yet mount a migration runner
nor swap-resume.

The selected manager now feeds scoped physical index batch receipts
into the native index-step operation. Native owns the generated
Committed/Indexing/Complete/Superseded transitions and decides whether
there is more work, a terminal completion, or a provider failure. The
operation reads the raw job, current generation and committed provider
profile in one catalogue transaction; a result must match the exact
previous row observation. A stale generation is superseded, never
completed; failed/read-only/no-progress receipts do not mark indexes
ready. Successful terminal commits retain opaque JSON fields. The
existing manager joins the terminal commit and provider finish before
releasing the worker lease, including cancellation during the commit
acknowledgement. Provider I/O, the maintenance wake and redacted error
recording remain on the existing manager; this is not yet an independent
Native FF worker.

The independent committed-generation runner now has a separate scoped
physical index facet (`swap_index_facet`). Zero-size admission is a
read-only provider identity observation, not a refresh; a batch is
bounded to 32 rows, revalidates the committed identity and returns the
actual counts. Its provider-only Python code cannot change a job or
choose a generation. Native owns launch/claim, published-phase recovery,
per-batch exact raw row admission, continuation, failure recording and
interruption. The FF/libuv work adapter transfers the unique physical
operation object with its exact batch value to the work lane and returns
only after the receipt is joined. A slot owner can then dispatch the
next batch or issue a joined pause; no Python MemorySwapManager is
constructed in this worker path. The common Resident mounts this worker under its generated single-job
background slot. Human `memory swap-resume` returns the exact running
status after durable launch admission, then submits one bounded batch
per joined receipt. An idempotent resume of the same active job reads
status without relaunching. A competing resume or manual refresh is
refused while the slot is owned; ordinary turns and inventory reads
remain live. `swap-cancel` joins the active batch before persisting pause.
Shutdown joins the in-flight batch and records interruption before
retiring the physical provider image and root lease. On cold attach of
the actual physical provider, a single native catalogue transaction
validates the whole pending set and reconciles only stale local jobs. It
never provisions a migration table on ordinary startup. A unique
unpaused job for the committed provider/head produces a detached exact
row/head observation; the normal FF background slot revalidates that
observation and the actual provider identity before auto-launching. A
known launch refusal records only its error at the same still-current
row, with separate effect evidence. Ambiguous runnable rows abort the
entire scan, foreign unpublished and unsupported prepublication work
remain unchanged, and a paused current job is not auto-resumed. Restart
after a joined interruption continues remaining physical batches. General
prepublication copy/fence/provider lifecycle and hot provider generation
registration remain separate.

For the selected Native migration adapter, prepublication ABI 1 now owns
ordinary candidate reservation, physical snapshot and its cursor receipt,
candidate preparation confirmation, incremental replay and cursor
settlement. Admission and settlement compare the exact job and current
head; a committed data effect can therefore be distinguished from an
unconfirmed catalogue receipt. Verification is a member of the exact
live source fence token (generation lifecycle ABI 2), not a caller-supplied
frozen flag. It observes the real target profile, holds the candidate
writer lease, checks the frozen source cursor and both content digests,
and settles the generated Verified transition. The physical provider still
owns preparation and the reviewed Dreaming path is unchanged. General
independent prepublication orchestration, final publication and dynamic
provider lifecycle remain separate work.

The selected ordinary publication path is now an exact source-fence
operation in generation lifecycle ABI 3. Its only external input besides
the job and candidate identities is the provider's tokenized lexical
archive contribution. The native owner reloads the exact Ready row,
retains an exclusive candidate reader/writer lease across its actual
profile, source/candidate content digests, revision snapshot, retryable
index observation, seal and catalogue publication transaction. It derives
readiness rather than accepting a caller flag. Its receipt distinguishes
physical seal extent from catalogue extent: a successful seal followed by
a refused catalogue CAS does not publish anything and does not report a
successful migration. The committed head, binding, archive records,
generation retirement and generated Commit transition are one catalogue
transaction. Reviewed Dreaming continues through its separate approved
publication path. Independent provider registration/mount and
prepublication orchestration remain outstanding.

The independent generation worker uses the typed `swap_generation_facet`
Portal contribution in physical language image ABI 10. Its native start
operation allocates a job and derives the target profile from the actual
provider describe receipt. The copy FF command owns snapshot, preparation
confirmation and the first catch-up. It returns a move-only prepared
continuation with the exact raw journal row and no live physical
repository/fence. The final FF command rejects stale continuation rows,
acquires the actual source fence, performs the last catch-up, verifies
both digests, requests lexical data for native-observed revision rows,
publishes and verifies the committed physical binding, and joins fence
release. A committed publication with failed binding remains committed;
its separate failure evidence never authorizes re-publication. The
built-in SQLiteVec provider implementation provides the physical effects;
it never updates a swap job or chooses the catalogue head. The common
Resident still needs to own the prepared continuation, maintenance/sleep
admission, live provider generation replacement, and background index
handoff; the independent worker alone is not public runtime admission.

The common Native Resident now mounts the generation worker for the
declared SQLiteVec provider. Human `memory swap <provider>` and
prepublication `swap-resume` enter the exact background slot;
postpublication resume retains the committed-index slot. Native job
creation/launch admission returns its exact durable status immediately,
before the physical copy is submitted. Its local operator sleep notice
and exact configuration delivery receipt gate the copy. Ordinary turns,
status and exact joined cancel remain available while copying. The generated
generation-background phase retains the prepared continuation, obtains
a real `ControlWorkKind::memory_maintenance` lease from the Resident,
joins final work, replaces the actual declared physical provider
factory from the committed generation, and releases that exact lease
before launching index continuation. Joined cancel wins over index
handoff; shutdown retains the runtime root and provider image until
in-flight copy/final work and release join. A lost launch delivery
never starts copying; known copy/finalization failure and interruption
record their error only at the exact durable row. An unconfirmed
fence/publication or failed committed binding fails closed.

Current limits are explicit: this common path admits the registered
SQLiteVec provider only, not arbitrary new provider registration.
It uses the acknowledged local operator response for socket-only
maintenance; a persisted external user route without unsolicited
delivery capability refuses before the physical fence. The external
notice port and generic provider mount/attach/detach lifecycle remain
migration work.

Cold startup recovers an abandoned source writer fence under the real
runtime root lease, even when the mounted provider does not offer
index refresh. A failed or uncertain fence recovery refuses readiness.
For a provider with generation and index capabilities, one transaction
selects an exact unpaused prepublication or committed-index job. Mixed
runnable jobs refuse atomically before modifying stale rows. Automatic
prepublication admission is restricted to the current source/target
provider and a known absent human reply route; a persisted route
requires explicit maintenance or a future unsolicited delivery port.
The worker rechecks the route around the physical describe and before
final freeze. A newly arrived route causes a durable refusal on the
exact job row, never an invented notice receipt. An admitted cold
job resumes through the same FF background owner and exact maintenance
lease as a human-triggered job. Its committed index handoff uses the raw
publication row and head rather than parsing the human status view,
so unrelated wide report data does not prevent indexing.

Physical language descriptor schema 3 declares an ordered
`review_providers` array of unique provider IDs and module names;
schema 2's single `review_provider` descriptor feeds the same roster.
The common Resident reads the exact published, non-retired,
non-collected catalogue binding, then mounts only its matching
declaration. Unselected modules are not imported. A declared roster
without the committed provider refuses startup. The provider identity
validator is shared with the Native L3 directory. The online human
`memory providers` response separates declared providers, the committed
identity, and the actual factory bound to that exact committed
generation; an unmounted or changed binding never masquerades as a
mounted provider. Review proposal staging uses the committed provider
instead of a constant. SQLite-specific inventory and offline embedding
migration still enforce their own schema and provider conditions.
Dynamic registration/retirement remains separate work.

Physical language image ABI 11 makes each index operation carry an
owning runtime root, provider and committed generation binding. The
human refresh worker checks that binding against the actual catalogue
before invoking an operation, and validates a successful receipt and
the catalogue again after the join. A changed binding before the call
is refused without effects; a mismatched or stale successful receipt
is unconfirmed, even if the physical effect did occur. The generic
core dispatch and presentation no longer hard-code SQLiteVec.
The declared index refresh facet must resolve at mount; optional swap
index and generation facets are independently resolved by the factory.
The cold worker scans only the actual index capability's provider and
generation, with prepublication admission enabled only when the
distinct generation facet exists. It refuses a stale scope before
changing any journal row. Postpublication launch checks the same
operation binding against the exact durable job and head before
describe, and the catalogue claim verifies the physical profile.
Swap status reports the actual committed provider. A status read
admitted while its job is running can join after background retirement;
the resident then joins one fresh read before reporting an idle job,
rather than combining a pre-terminal journal snapshot with a terminal
slot observation. This repeats only read-only status, never a launch,
resume or pause effect. The SQLiteVec
implementation continues to own all its physical embedding/index
rules; another declared provider can implement the same typed receipt
contract without a new core branch. Cross-provider generation transfer uses the separately scoped target facet described below.

Physical language image ABI 12 requires the review binding facet.
Cold mounting is no longer inferred from a successful import: the
resident owns a real generated L3 directory claim and exact binding
operation. Its FF worker observes the committed catalogue before and
after invoking the provider's read-only repository observation. The
provider must return the exact provider, selected and actual repository
generation, and an affirmative readiness receipt. SQLiteVec observes
its physical repository and required review schema without provisioning
storage or claiming an embedding profile; this proof does not assert
embedding service health. A failure settles the exact binding as an
abort and withdraws its membership. The review factory is published
only after successful settlement. An ordinary generation publication
uses the already-joined physical bind receipt from final work to
replace the active factory under its exact mount ticket, rather than
issuing a duplicate provider action. Runtime admission and published
roster facts require that same directory membership and selection.
Shutdown withdraws the exact mount after all operation joins, before
retiring the physical language image.

Physical language ABI 13 admits an explicitly unbound registration
proof for a non-selected provider. The native resident exposes the
existing human-only `memory.attach` and `memory.detach` configuration
methods (and the corresponding `pal-native memory attach/detach NAME`
CLI commands) under the exact Memory configuration lease. An attach
is refused while dialogue, review, model side work or a migration owns
the required lane. An active attach re-observes its existing bound
repository, not a second generation. Active detach is forbidden until
a managed migration changes the selection. An inactive declared
provider gets an exact membership claim and an independent factory;
the FF observation is made against the unchanged committed binding.
Only a valid unbound proof publishes the claim. An unbound factory
owns no generation and cannot mint ordinary review or index operations.
It may contribute a generation migration facet only with an explicit
source binding from the native maintenance owner.
Its mounting does not modify catalogue selection or provision storage.
Repeated attach/detach is idempotent; a failed proof rolls back only
the exact pending claim. Before detach, the worker re-observes the
committed binding, and native withdrawal checks the exact ticket.
The roster lists attached unbound capabilities without representing
them as active backends. Shutdown joins a pending attachment before
withdrawing the exact inactive and active factory memberships. The
stateless Python factory owns no persistent physical repository;
retirement releases its owning values, while the stable optional
interpreter retains normal module import caching until image retirement.
No arbitrary module loading is exposed: only the previously declared
provider IDs can be mounted. Adding new declarations to a live plugin
roster remains distinct work.

Physical language ABI 14 separates the generation operation's exact
source runtime/provider/generation from the target provider identity.
The native owner may use a separately attached unbound target factory
only for this typed migration scope, with both generation and
postpublication index contributions available. Launch validates the
operation's binding against the exact durable source/target job; the
catalogue claim rechecks the current source provider after describe.
The source's canonical snapshot, replay and final fence remain owned
by the native storage coordinator. The target physical provider
prepares only the candidate, reports its own profile, and binds only
after the native publication transaction. Source and target provider
conditions are distinct throughout failure recording.

After a cross-provider publication and exact target bind, the common
owner settles selection against the target's already retained mount
ticket. The old source's membership remains attached as an unbound
factory, with no retired generation authority. The target's new bound
factory takes over the actual operations, and native index continuation
uses that exact committed identity. Neither provider can select the
catalogue head or reinterpret another provider's generation as current.
The canonical storage format still needs to be supported by the
physical facet: this does not admit arbitrary unrelated databases.
The cross-provider physical fixture uses the real SQLite repository
implementation with a second provider identity and actual generation
contents, not a simulated journal completion. On cold restart, the scan separately observes the actual committed
index capability and the generation-target declarations. A unique
unpaused cross-provider job with an unchanged source binding and no
persisted human notice route can authorize restoration of its one
declared target. Only that selected module is imported; the same
native attach claim/physical proof/rollback code used by human
lifecycle controls obtains its unbound target factory. Both migration
and subsequent index capabilities must resolve before publication of
the mount. Target failure records the diagnostic only on the exact
unpaused durable row, with no copy or guessed head change. A paused,
foreign, ambiguous or notice-requiring job does not automatically
restore a target. A source without its own index capability can still
migrate to an authorized target. The admitted raw job/head and route
are rechecked before actual copy and freeze by the existing execution
path. A committed target is recovered as the current provider and
only its indexing continuation is resumed, not publication.

### Reviewed candidate publication

A semantic merge intentionally changes the content digest. The ordinary
generation publisher still requires identical content. The native
`publication::publish_reviewed` entry accepts a separate review receipt
from the semantic reviewer, including the exact persisted publishing
report, source cursor and two content digests. The reviewer owns semantic
correctness. Memory verifies the physical generations and binds the run
to the source head, private candidate and existing provider profile.
No ordinary snapshot or replay can replace the reviewed content.

The caller holds the source fence through completion. Memory takes the
exclusive candidate lease, checks revision contributions, and reports
seal and catalogue settlement separately. A failed catalogue transaction
leaves the publishing run and old head intact even when seal committed.
The final transaction repeats admission, advances the generated swap
relation, and commits journal, archive, run status and head together.
The direct driver covers this entry. Resident plugin composition still
needs to supply the reviewer and its receipt.

The resident FF storage worker accepts an owning
`swap_generation::Reviewed` command after semantic review. It resolves
the existing binding from the catalogue, checks the physical facet and
profile, then carries the exact projection into publication. It shares
the fence, lexical archive, post-commit bind and release with migration.
Only backend changes require a backend-change notice. A reviewed run
does not create an ordinary resumable copy job. Callers must inspect
publication extent independently of physical bind and cleanup, and
must never retry a committed merge after a bind failure.

The worker is a finalization port. Its caller must hold resident
maintenance admission and arrange lifecycle recovery. The pinned
Dreaming test hands off a closed candidate and releases the legacy
fence before the native worker acquires its own. A late source write
in that window rejects the receipt. This test does not establish
continuous maintenance ownership for an installed Dreaming plugin.

### Dreaming model boundary

The installed plugin uses its own Dreaming image. It does not import the
portable Python pipeline. The image compiles immutable fact, case and
independent review prompts once per captured endpoint pair. The adapter
provides schema and prompt resources, preserving JSON field order and the
canonical spelling of large provider integers and floating-point values in
the persisted fingerprint. Each request reuses a frozen head with its own
user body and optional structural correction.

The image checks one level of cache entries in a single read transaction.
Its Jacquard batch plan issues measurement, generation and correction
orders for cache misses. The adapter calls the isolated text port, passes
the same immutable measured request to generation and returns completion
facts. The image accounts for usage and distinguishes truncated, failed
and complete responses. Dreaming ABI v4 consumes raw model text. The
image validates the strict output schema, fills declared defaults, checks
primary member coverage, enriches retrieval fields and orders candidates
by input identity. Only the active batch of up to three normalized
candidates remains in the plan during review. Source documents, raw
responses and read transactions are released before a model call.

Review requests carry detached copies of the candidate. The original
stays in the image until a disposition is issued. A failed review retains
the originals. Capacity failures without a completed check have no cache
record. Invalid model output consumes a bounded correction attempt.
Corrections use fixed diagnostics without copying rejected model text.
A mismatched ticket, source order or group identity fails the adapter
call without consuming a correction. The adapter supplies plugin data
objects, diagnostic redaction, physical timeouts and cancellation.
Update the loader, image and plugin facade together for this protocol.

### Native Dreaming catalogue

The Dreaming image owns SQLite settings, manual reservations, scheduled
claims and reports. The plugin adapter reads initial TOML defaults, computes
cron occurrences with the existing timezone rules and renders control cards.
The image compares the original settings and deadline inside the write
transaction before using a computed calendar result. Claiming a slot and
advancing its deadline commit together. A reminder receipt only updates
the matching run, status and original report, so a late callback cannot
replace a newer attempt.

### Native Dreaming workspaces

The Dreaming image checks the current SQLite provider, generation and
tombstones in one catalogue read before each review level and again before
accepting coverage. No read transaction spans a model request. Revision
projection shares the SQLite indexer's lexical preparation. Only text needing
dictionary segmentation crosses the jieba boundary. The archive writer
rechecks the provider, generation and exact revision rows in its transaction.

The same native tree reduction drives a private preview and a scheduled
review. It accepts ordered cluster IDs, approved source lists, private
write receipts and the next snapshot's document IDs. Every source must
belong to its reviewed node and may be consumed once. Every new ID must
be fresh. Documents in completed groups remain part of the coverage check
until the final level. Only IDs, notes and receipts pass through this
reduction. The adapter retains the original reference documents and joins
the preview's before and after bodies after each successful reduction.

A dry run creates one private generation under
`memory/dry_runs/<id>/memory/generations/preview`. Its separate catalogue
has no published head. SQLite backup copies the borrowed source directly to
the candidate. The SQLite plugin purges inherited tombstones before discovery.
An existing workspace is rejected, including one left by a failed run.
The preview never migrates or publishes the active generation.

During a real review, Dreaming ABI v4 holds the candidate's shared
`readers.lock` through the final review receipt. The native owner checks the
head and private generation after acquiring the lock. An active pin keeps the
plugin image loaded. Cancellation joins pending acquisition before releasing
the pin. No Python database connection is needed to keep a candidate alive.

### Dreaming input identity

For each level the adapter detaches source rows before the first model
await. The Dreaming image projects the same semantic fields for discovery,
merge, review and pair fingerprints. It owns the topic ordering, search
text fallback, case fields, member and reference order, and the
configuration-bound SHA-256 key. Storage counters and rendered text stay
out of prompts and fingerprints.

The adapter encodes opaque payload values as individual JSON fragments.
This retains nested insertion order, floating-point spelling and large
integer IDs. The image verifies each fragment before insertion. The
canonical JSON codec uses sorted keys and compact separators for cache
identity, while model requests retain their original field order and
spacing. Each prepared group uses one key from lookup through save.
Run the installed-image tests in `tests/test_native_dreaming_batch.py`
to compare bytes and check changes during an asynchronous measurement.

At review completion the image folds the ordered replacement receipts over
the original IDs. Each donor must still be present. A retired ID cannot
become a successor, and a successor can donate to a later merge only once.
The resulting IDs must equal both the settled frontier and the final
private snapshot. The image emits the report and requests publication
only for a changed, non-preview review bound to a candidate and attempt.
The adapter performs the requested verification and transports the report.
Resident publication still rechecks the source under the write fence.
