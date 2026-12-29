# Resident mapped recovery journal (v2)

The resident owns conversation state. Plugin state transfer uses the
[offline sidecar migration](../../docs/native_sidecar_migration.md#offline-database-preparation).
Always restore an active checkpoint with its matching artifact store and
endpoint configuration. The map keys in `turn_records` and `message_records`
are indexes. Only the separate order lists define order. Preserve payload
ordering for model replay.

Archive preparation establishes the current layout before opening the daily
reader. New daily headers and plans use sorted keys for the portable digest.
Interrupted version-one native writes retain the header order that produced
their recorded bytes and digests. Verify the recorded prefix and plan before
retrying an append.

This is a selected, real resident storage implementation, not the searchable
dialogue archive or sidecar state store. Select a native resident plus
`PAL_NATIVE_PERSISTENCE_PILOT=1`. A missing native capability is an error,
not a fallback. With the independently selected native L1 owner
(`PAL_NATIVE_HISTORY_PAYLOAD_PILOT=1`), ordinary checkpoints also require
`HISTORY_CHECKPOINT_DELTA_ENABLED=1`. New native v2 roots and explicitly imported roots are
supported. The current portable Python runtime reads/writes the same format;
an unselected empty/legacy root retains v1.

## Daily archive range receipts

After the explicit legacy layout migration, a native resident stages a
versioned archive task in the existing authenticated outbox. A committed
history cut authorizes the task, not a newly generated L snapshot. Before
any JSONL write, the outbox durably records the date partitions, exact
starting file identities/offsets, bounded preceding-byte anchors and
SHA-256 of the deterministic serialized content. The existing redacted
rows are the only durable body copy. Timestamp partitioning and the old
JSON codec remain at the cold Python boundary.

The exception-disabled native range operation takes only owning values
through Portal. It checks the declared range, the already-present byte
prefix and the file identity, writes only the missing suffix, and returns
a committed receipt only after file and directory synchronization. A
failed or uncertain receipt leaves the same task pending. A complete
matching retry writes zero bytes; an older reappearing task may verify
its exact range without modifying any later bytes. Conflicting content
is preserved and refused. No truncation or per-message history index is
needed for ordinary native archive publication.

The range service v2 accepts the entire ordered task as one typed Portal
command. It validates every partition digest before opening any output,
holds one archive directory fence over the ordered publication and
atomically installs each completed day cursor in C++. One batch receipt
identifies the joined partition prefix and any failing ordinal, code,
extent and cleanup diagnostic. A cursor failure after a durable range
retains the task and can rejoin the range without rewriting it.

Each day has a small native file-boundary cursor (not commit authority) so a
warm append, including after a process restart, does not parse old
messages. The prior Python cursor schema reads unchanged. Changed/adopted files receive cold format validation. Legacy
pending batches and the rare late-cancelled-batch ownership check retain
the prior explicit cold path.

The selected native resident now also binds `ArchiveOutbox` for the
existing encrypted ledger. OpenSSL derives the same purpose-separated
Fernet key from the deployment master, owned by the native receiver;
read-only inspection of an empty inventory never provisions a key.
Native inventory/authentication returns either the entire ordered set
or a typed refusal, and native writes/retirement provide exact durable
receipts through the existing directory fence and atomic rename. The
outer envelope, operation filename and historical JSON byte codec are
unchanged. Missing-key or malformed-file evidence is not overwritten.
The existing Python outbox coordinator, cold JSON codec and offloaded
storage caller remain; this is not yet the independent FF archive service. Directory fencing coordinates native
writers, not non-cooperating external edits. The bounded anchor is not a
cryptographic proof of all preceding historical bytes against an
unrestricted same-user writer.

`spec/memory/ArchiveRangeReceipt.tla` checks the two-task, two-day crash
prefix/receipt contract, and the negative configurations demonstrate
that early retirement and blind replay violate it. The native range
operation itself has no new lifecycle state machine.

## Static checkpoint manifest

`ResidentManifest` is a main-lane, value-only Portal owner. It retains at most
one successful compile receipt for the exact host and ordered immutable module
schema descriptors, with a 64 KiB accounting budget. Larger valid inventories
still compile but are not cached. Invalid queries never receive a previous
success. Exact/upgrade checks validate each stored record independently;
no callback or payload is retained. The version 7 recovery command
joins the authenticated native journal's sequence and stored digest to
the detached packed envelope, checks the full module inventory, and
applies only the established compatible schema/checklist upgrade before
any reference protection or module callback. For the native History
composition it detaches the original L1 records, Memory ledger and
saved HistoryRoot from the admitted module envelope: the remaining memory
DTO is empty. The optional root is normalized by the shared native legacy
JSON display codec (also used by the identity owner) and travels as
MessagePack directly to the private table candidate. The native
History reader derives the existing explicit reference facts before
protection. Canonical references are deduplicated on the native value
owner and returned as typed rows, in the exact first-position/last-value
order; only noncanonical cold records use the established legacy value
converter. The detached records feed the private table candidate.
The native metadata owner consumes the bounded packed ledger directly,
including all unknown fields for schema refusal and retired projection
validation. Its detached command refuses embedded L1 or history root.
The whole-envelope read is retained only for an explicitly
portable state-port composition. No parsing failure selects that route.
The snapshot transaction and module-specific payload validation are
unchanged. The adapter resolves current port objects
from the receipt on each use, so replacing a port with identical schema facts
does not retain stale callbacks. There is no change to the manifest digest or
on-disk identity.

## Ownership and commit protocol

The native journal lives in a stable Lease owner cell on a dedicated bounded
FF/libuv storage lane. Synchronous disk work blocks only that lane.
The native resident selects the separate `AsyncResidentJournal` Portal
service (`PERSISTENCE_ASYNC_ENABLED=1`); its owner loop submits owning
values to FF and joins the exact ticket through a descriptor wake and FF
SPSC completion queue, without a Python worker thread. The three-argument
blocking `ResidentJournal` service remains available for private/offline
synchronous callers. Native history checkpoints also carry the detached
typed memory metadata values (epoch, background IDs, durable receipt
rows and the history-root checkpoint stamp) to the same storage lane.
The stamp retains cut position, incarnation, generation and the existing
diagnostic-only abandoned-run value. Archive reconciliation uses that
same acknowledged incarnation instead of a separate Python root map. The codec writes those fields directly
into the snapshot before the existing index/delta machinery; the packed
shell must not also contain those fields. The on-disk schema and
commit protocol are unchanged. An exclusive read/write directory-inode flock is
shared by the current v1 and v2 writers. Readers hold the shared fence until
encrypted mapping, decoding and value reconstruction join. No naked native
history references or Lease tokens cross the storage lane.

Every committed head is a fixed 120-byte file, `resident_state.v2.head`.
It authenticates a generation identity (32 bytes), sequence, committed
extent, and last record digest with a purpose-separated HMAC-SHA256 key.
A generation file `resident_state.v2.<64 hex digits>.log` contains a base
record then zero or more typed set/delete/append deltas. Each record is a
104-byte big-endian header, MessagePack ciphertext, and 16-byte AES-256-GCM
tag. The authenticated fields include kind, previous sequence, payload
length, prior digest and fresh 256-bit salt; the generation identity is
additional AAD. The record key is HMAC-SHA256(master, distinct record label,
generation and salt); the first 12 salt bytes are the GCM nonce. Each attempt
derives a fresh record key/nonce pair, independent of sequence retries. As
with cryptographic random identifiers, uniqueness is probabilistic at a
256-bit security scale, not a claim of a deterministic global nonce counter.
Master keys remain in the existing deployment key store.

Publication order:

1. Hold the writer fence and compare the authenticated disk cursor with the
   owner's loaded cursor. Refuse stale concurrent writers; do not refresh
   silently. On an explicit uncertain retry, authenticate/load actual state
   and publish a fresh independent base.
2. Append only beyond the committed extent (trim an uncommitted tail under
   the fence) or create a new no-replace generation. Sync its data, and the
   directory for a new generation.
3. Write and sync an authenticated temporary head, atomically replace the
   head, and sync the directory. Only this successful receipt advances the
   owner cursor. A failed directory sync after rename reports unknown
   extent. A failed earlier operation does not authorize a new cursor.
4. Only after committed head synchronization retire the previously selected
   generation under the exclusive fence. A cleanup failure is separately
   reported with a committed receipt. Failed/uncertain publications and
   explicit corrupt-state reset may leave unreferenced encrypted evidence;
   normal rebase never silently destroys a corrupted recovery point.

Restore maps only the authenticated committed ciphertext extent with
`PROT_READ | MAP_PRIVATE`; plaintext is decoded into private owned
memory, never mapped files. Complete malformed/tampered committed records,
missing committed bytes, wrong keys and missing heads with v2 generation
evidence do not fall back to a v1 checkpoint. Authenticated chain verification
happens on explicit restore/replay and before rebase; ordinary append
checks the authenticated head and the cached file identity/timestamps,
reverifying the complete chain on changed file metadata. Like the old
local journal, an attacker with same-user unrestricted disk access could
replay an older authentic head+generation, or alter a file without a
cooperative lock; no external trusted monotonic counter or filesystem
integrity primitive is claimed. A non-cooperating truncate of a mapped
file is outside the writer-fence contract. Record and extent bounds are
256 MiB and 8 GiB respectively, with a bounded native MessagePack SAX parser.

`ResidentJournalPhase` is generated by Jacquard: Cold/Ready/Uncertain/Faulted/
Closed. A failed authenticated read enters Faulted, where ordinary save
cannot mutate the disk until a successful explicit load or authorized reset.
No ordinary append can advance from an uncertain cursor; actual head load
must precede a fresh synchronized commit. `ResidentJournalSafety` verifies
the bounded cursor/fence/reset properties, with deliberately broken guard
mutants. These are model claims about the declared bounds and native
admission contract, not proofs of arbitrary filesystem or crypto behavior.

## Offline format migration and rollback

**Stop/quiesce the target runtime externally before operating on its recovery
point.** Neither this script nor the runtime restarts a live Pal.

```sh
python scripts/migrate_resident_journal.py import-v1 /private/runtime
python scripts/migrate_resident_journal.py export-v1 /private/runtime /private/export-artifact
```

Import authenticates and replays v1 under the same exclusive fence and
publishes a v2 base preserving its sequence. It verifies a v2 readback and
does not delete the original encrypted v1 artifacts. Export writes a
verified v1 checkpoint artifact to a distinct empty destination, encrypted
with the **source deployment key**. It does not export that key or relocate
absolute snapshot references. The artifact is for offline legacy recovery
of that source deployment, not a stand-alone runtime clone. Current Python
rollback does not require export: it selects v2 directly and can continue
checkpointing without native code. An old binary unaware of v2 requires
explicit offline recovery administration; do not run it against a live v2
runtime or assume retained v1 files are current.

## Scope and remaining migration

The selected native store owns its authenticated head, indexed L1 values,
native typed delta calculation, mmap replay, encryption, publication,
and failure states. With native L1 selected, checkpoint capture takes the
following ownership path:

- The resident thread owns a stable `OwnerCell<TurnTable>`. Read-only
  lookups use scoped read Lease; stream mutation and derived cache refresh
  (including checkpoint export) use its exclusive writer. A foreign thread
  is refused before any Lease access. The capture contains only owning
  values: a process-local non-reused table identity, complete ordered
  record-token metadata, changed/new turns encoded as MessagePack, and
  exact explicit file-reference metadata cached by turn token.
- Python collects the other module payloads (the memory shell contains
  an empty L1 list), retains the exported file references with the
  existing prepared/durable snapshot ownership protocol, and passes the
  capture bytes through Portal. No L1 compatibility decoding/encoding
  or stable turn payload scan is required on an ordinary checkpoint.
- The storage lane is the sole authority for its acknowledged token
  cursor. A partial capture must match that exact table identity and
  ordered base, with every changed turn present exactly once and no
  extra records. It prepares shell deltas and changed-record map nodes,
  deletes removed records, and merges already allocated nodes only
  after the authenticated head commit. Stable records are not copied,
  compared or reserialized; the ordered identity metadata still costs
  linear work in the number of turns. Explicit rebase materializes the
  full baseline; restore/reset/archives retain full snapshot semantics.
  A committed byte-identical no-op may acknowledge newer tokens; an
  unknown write invalidates the cursor. The next valid capture must be
  full and re-establish the authenticated disk state. The Python cursor
  is merely a success-receipt export hint, never a storage authority.
- No Lease, raw reference, Python callback, or owning history object
  crosses the storage lane. The wire format is unchanged, so the current
  Python runtime reads the same durable recovery points.

The storage producer accesses only its own journal Lease cell, completion
queue and write descriptor. The resident thread holds a separate Lease
cell for one generated admission slot and consumes its exact ticket after
observing readiness; stale joins and second submissions are refused.
The owner asyncio loop never enters the FF worker or reads the descriptor
itself. Its reader is installed before admission, and cancellation (even
repeated cancellation) joins the actual completion before it propagates.
Close refuses an outstanding ticket. A failed notification preserves the
physical receipt and reports the transport failure; destructor retirement
joins the producer before destroying the queue. The generated
`ResidentJournalSlot` topology and `ResidentJournalSlotSafety` model
check the one-credit protocol, exact joins and wake/receipt order with
wrong-ticket, early-take and dropped-cancellation-ticket mutants.

Searchable dialogue archive, sidecar state and runtime key provisioning
are unchanged. The TLA+ payload-guard model
(`ResidentHistoryRevision`) checks an exact reconstructed image, the
acknowledged base and invalidation on uncertain write; stale-base,
missing-change and unknown-ack mutants are checked in addition to the
generated disk phase and guarded fence model.

```sh
python scripts/native/spec/check_resident_journal.py \
  --jacquard <pinned-jacquard> --jar <approved-tla2tools.jar> \
  --output <private-verification-dir>
ctest --test-dir <native-build> -R native_resident_journal_test
PAL_NATIVE_LIVE_DIR=<native-build> python -m pytest -q tests/test_mapped_resident_journal.py tests/test_native_runtime_http.py
```

### Native confirmed-reset storage transaction

The native Memory checkpoint owner has an explicit closed-history reset
storage contract. It admits the exact last durable table/cut, refuses
unbound reference protection and missing/malformed fresh module
contributions, and creates a detached new incarnation without changing the
old in-memory graph. Its one FF storage receipt represents the generated
`ResidentResetCommit` phase:

1. Authenticate the old head and reconcile its existing archive debt.
2. Release that shared guard, stage the exact old native searchable archive,
   and durably bind the prepared archive to the fresh incarnation.
3. Rebase a complete new checkpoint using the journal's own authenticated
   predecessor CAS. Unknown or stale publication never yields a new
   in-memory owner.
4. Guard the newly committed head and join its archive publication. A
   failed post-commit calendar operation retains the new durable candidate
   and fences further saves until exact archive reconciliation succeeds.

The old graph remains intact up to the positive durable receipt. The
enclosing resident must publish the matching fresh auxiliary owners
together with the returned Memory graph. This is not the corrupt-head
operator reset, and it neither executes commands nor bypasses confirmation.
The independent native human control entry consumes this contract only
after its exact one-use reset confirmation. It publishes the matching
fresh auxiliary graph and refuses further ingress on a failed join.

The full `check_resident_journal.py` gate includes the reset topology
and receipt safety model. For a focused check:

```sh
python scripts/native/spec/check_reset_commit.py \
  --jacquard <pinned-jacquard> --jar <approved-tla2tools.jar> \
  --output <private-verification-dir>
ctest --test-dir <native-build> -R 'native_memory_checkpoint_reset'
```

## Local evidence and performance boundary

Native and portable writers alternated through 99 randomized history
mutations/rebases and agreed on every decoded snapshot. The release and
Lease-checking/UBSan no-exception driver exercised real mapped files,
malformed MessagePack, stale writers, shared-reader refusal, authenticated
head/record corruption, uncommitted tails, and a real head rename followed
by injected directory-sync failure. The actual native resident loopback
test saved v2 at shutdown and reopened the same runtime root with the
current Python resident, which restored and durably rebased it. The
selected runtime test forbids all blocking native journal facade calls;
the revision mode also forbids full Python L1 capture.

In a local checkpoint-only microbenchmark (12 stage-only changes after a
base containing 32 or 256 turns with ~10 KiB text each), median save times
in ms for v1 Python / v2 Python / v2 native were 0.35 / 1.36 / 0.87
and 0.81 / 6.33 / 9.91 respectively. Delta bytes were 305 / 267 / 267.
Restore at 256 turns was 20.37 / 7.51 / 17.18 ms. These are synthetic
warm snapshots with reused Python strings, not whole-process PSS or
real turn latency. That baseline was measured before direct history revision capture.

For the direct revision path, run the reproducible private-root capture
plus save benchmark (set `PYTHONPATH` to the native build and source):

```sh
python scripts/native/persistence/benchmark_history_delta.py --turns 32 256 --repeats 12
```

On the local SSD, the synthetic 256-turn stage-only workload measured
2.62 / 12.81 / 8.43 / **0.56 ms** median for v1 Python, v2 Python,
native full capture, and native revision capture respectively; draft-only
mutations measured 2.90 / 13.27 / 8.59 / **0.66 ms**. At 32 turns the
stage-only medians were 0.45 / 1.63 / 1.07 / **0.15 ms**. Native revision
and v2 full capture emitted equal median delta sizes (267 bytes stage
only, 424 bytes draft change). These measurements include L1 capture and
synchronized writes, but exclude other module capture, transport and
overall resident process resources; they are not a blanket runtime
speed improvement claim. The benchmark additionally measures
`native_revision_thread` (the former Python compatibility worker) and
`native_revision_async` (FF descriptor receipt) on the same workload.
In one 12-sample run, the 32-turn medians for stage-only capture+save were
0.213 ms with the worker and 0.184 ms with the descriptor; at 256 turns
they were 0.482 and 0.533 ms, with draft-change medians 0.583 and 0.580 ms.
The direct FF path removes the extra Python scheduling context and gives
an exact cancellation/closure contract; these small samples do not
establish a universal latency reduction from the crossing change alone.

### Resident snapshot transaction

`ResidentSnapshotTransaction` owns the ordered capture, restore and
reset callback transaction. The manifest admits a fixed module inventory;
each callback request carries action, exact ticket, index and module
identity. The native transaction joins the matching receipt before
advancing. Restore cannot install any candidate until every module has
prepared; finish cannot run until all installs have returned. Reset
visits the reverse order and accumulates ordinary independent reset
failures; cancellation stops further dispatch. Failed install/finish
is explicit, not represented as a rollback of already-applied module
effects.

The Python boundary holds the actual extension callback/candidate values
and awaits them. It does not own the native phase, index or reset failure
continuation decision. The transaction is owner-thread-affine and
per-operation; existing FF Journal ownership and storage receipts remain
separate. Its generated Jacquard relation and bounded business safety
model have an executable conforming checker:

```sh
python scripts/native/spec/check_snapshot_transaction.py \
  --jacquard /path/to/jacquard --jar /path/to/pinned/tla2tools.jar \
  --output build/snapshot-transaction-tlc
```

The checker verifies generated-relation freshness, the topology, the
receipt/barrier properties, and expected wrong-receipt/early-install
mutant failures. It does not claim proof of arbitrary module effects.

### Delayed archive coverage proof

Only the exceptional `verify_published` disposition requires checking
already-published message identities. The native outbox adapter now sends
selected day/identity pairs through `verify_archive_membership`; the C++
range library reads under the shared archive-directory fence. It validates
all complete JSONL rows in each requested day, matches exact string keys,
does not retain a dictionary of historical body fingerprints, and verifies
the opened and named file identities before publishing a read receipt.
A torn last line is excluded, as with the historical reader. Missing
coverage is an explicit negative result; malformed data or a busy,
changed, or unavailable file is a typed refusal. Neither kind of result
writes to the archive. The calling outbox's existing exact-digest
retirement still requires a positive proof.

The old date adapter still supplies day grouping for this cold operation,
preserving its legacy timezone interpretation. Ordinary incremental
calendar publication does not run this check or introduce a dedup scan.

### Current-format reconciliation owner

The v11 archive outbox contract consumes one immutable checkpoint fact
inventory and current range capability. The owner authenticates and
classifies the complete pending inventory before effects, preserves the
existing planned-task priority, and processes the current calendar
records itself: exact-digest retirement, checkpoint-bound promotion,
FF range task completion, and final retirement. Late current-format
records use native calendar date resolution and the native membership
proof; no row bodies or date-adapter calls cross Python. A failed
membership or physical receipt stops the operation and retains the
unretired record. The compound result distinguishes the stage that
stopped the inventory and joins all calendar task receipts already
observed. Its top-level status is the inventory/failed-effect receipt,
not a claim of an atomic multi-file transaction or automatic rollback.

The explicit pre-calendar on-disk formats retain their existing
cold migration adapter. The owner yields only the next older record
when an older plan must run, and the caller must complete that record
before requesting the remaining inventory. This is a versioned storage
boundary, not a native error fallback. The current schema never enters
that adapter. The Python caller still supplies the admitted checkpoint
facts, joins detached diagnostics and offloads the synchronous archive
service. A standalone FF storage-lane coordinator and retirement of
the explicit older schema converter remain migration work.

### Asynchronous archive operations on the existing storage lane

`PERSISTENCE_ARCHIVE_LANE_ENABLED=2` binds the typed archive reconciliation,
authored/prepared staging, reset-target and inventory commands on the
same FF/libuv producer that owns the journal. The archive completion
channel carries an explicitly tagged reconcile/write/inventory value. It does
not create a second permanent thread. The archive ledger/key owner is
created lazily on that producer after a nonempty inventory and destroyed
there when the lane joins. A read-only lane refuses archive mutation.
Separate typed completion queues and wake descriptors retain the exact
journal and archive receipt types, with their ticket identity scoped to
the respective command family. The existing generated JournalSlot relation
is reused for both. Each admission checks the other slot is idle, and
normal close prechecks both slots before closing either. The combined
`ResidentStorageLaneSafety.tla` model and its two expected counterexamples
check single flight and paired close through the existing pinned
`check_resident_journal.py` gate. Exact-ticket and physical join guards are
also tested in the actual driver.

The selected v2 resident's checkpoint archive effect now awaits this
typed receipt through the existing descriptor adapter. Cancellation
cannot abandon a physical archive command; completed calendar receipts
are applied before cancellation or a transport refusal is reported.
The ordinary current-format reconciliation issues no Python worker
job. The explicit older-record conversion can still use the cold worker
adapter and joins it before proceeding. The already acknowledged archive
facts cross as owning values, not leases or Python callbacks.

The current resident stages immutable native archive capsules through
an explicit asynchronous CompactionCommitHooks contract. A stage receipt
must join before the memory owner installs the compact candidate; reset
also joins staging and the target association before its existing
checkpoint commit. All four current-format archive operations now use
the single storage lane, including pending inventory. Read-only inventory
does not bind or provision archive key material; a read-only lane refuses
mutations. The Python facade serializes the resident writer and compact
staging submissions using the existing resident writer boundary, without
holding a threading lock across an async storage join. The synchronous
API remains for explicit offline readers and pre-calendar migration,
and inspection remains a cold diagnostic. The full independent
MemoryService/Resident composition is not yet complete.

### Revision-scoped shell comparison

A validated partial history update compares the journal's indexed snapshot
directly with the incoming shell. The comparison omits exactly
`modules.memory.payload.turn_records` at that path. The revision cursor
supplies the removed and changed records separately. Any replacement of a
map above this path still promotes the write to a materialized base.
Identically named fields in another module and full-snapshot deltas retain
ordinary comparison. The journal format and the authenticated commit point
are unchanged.

### Closed Responses wire checkpoint experiment

The isolated `native_closed_wire_checkpoint_driver` exercises a candidate
history leaf format. Production restore still uses IR. The test uses a
synthetic key, a private root and a fixture binding. Never point this
driver at a user runtime.

The model projection driver records reused upload bytes from the real
Responses shape. For the fixture each closed segment consists of one
complete run of JSON objects. The first object of a subsequent run carries
its leading comma. The encoder records UTF-8 byte ends while appending each item.
It stores each run once alongside its cut, predecessor, ordinal, binding
and private facts. A single authenticated journal update commits both
rails. Only the new leaf enters the next history delta.

An independent reader validates the journal and the binding, checks
the authenticated index against delimiters without reparsing the body,
and seals the recovered strings into resident upload chunks. The ordinary wire assembler borrows those chunks
and receives a fresh request shell and R. The Python fixture independently
checks offsets and compares complete request bytes with the shape's HTTP
output. The restored prefix keeps the satellite index outside the upload.

The probe still copies bytes into the journal envelope and authenticates
and decodes the checkpoint before reuse. It does not map encrypted file
pages directly into a request. Its capture hook is test-only. Production
adoption requires an explicit shape-issued closed-cut contract, versioned
policy compatibility, retained replay and archive facts, active R recovery,
and migration of existing IR roots. Open seams, dynamic markers and socket
continuation require their own shape evidence. Never infer compatibility
from a model name, chunk reuse or a successful HTTP submission.

Run from the checkout with a resident-enabled Release build.

```sh
cmake --build build/native-release -j4 --target native_closed_wire_checkpoint_driver native_model_projection_driver pal_model_openai_response native_resident_journal_driver
ctest --test-dir build/native-release -R '^native_resident_journal_test$' --output-on-failure
PAL_NATIVE_MODEL_BUILD=$PWD/build/native-release PYTHONPATH=python .venv/bin/python -m pytest -q tests/isolated_demo/developer/test_native_lr_projection.py::test_closed_responses_checkpoint_restarts_without_left_ir
```

The switch probe tests two independent conditions. The installed resident
must first admit replay for the destination. A mirror of the same origin
can retain opaque reasoning across a round trip. The cross-shape fixture
performs semantic compaction on the source before submitting to the target.
Separately, the experimental byte test supplies a compatible wire generation
and changes the model ID. It compares the resulting bytes with a fresh
full-IR projection by the destination shape. This fixture declaration
cannot authorize replay in the resident. A mismatched generation, shape
or policy returns no wire bytes and leaves the original cut readable.

#### Responses satellite and archive probe

The second probe feeds the exact authored segments used by the shape to
the native driver. It supports one closed turn per block, ordinary text
and paired tool calls/results within the block. It checks the encoder's
item offsets, content, call identities and arguments against the source
before writing. The test supplies canonical aliases. Message spans are
half-open item ranges local to their block. The sibling index retains
timestamps, origin, direct and indirect aliases, outcome, effect and
snapshot references. No old message batch is supplied to the wire reader.

The native archive projection selects visible rows before the original
messages expire. A row stores an item number when its exact source text
matches. The supported paths are content[0].text and output[0].text.
Merged interjection sources, differing delivered replies and masked
snapshot previews own their irrecoverable text. Only retirement reads
the referenced items, finalizes redaction and stages the outbox. Separate
processes simulate a committed successor and reconcile the ledger. The
tests obstruct the archive directory, retry and check idempotence. They
compare daily files with the full message baseline, ignoring only the
header creation time. This fixture simulates the successor identity,
without running the resident's compact decision or replacing live state.

The semantic test sends the reassembled request to a loopback stub and
validates its handoff document with the native candidate validator.
Only known snapshot IDs may survive. A fresh Anthropic shape encodes the
rendered summary. This checks the payload boundary, without testing a
provider's summarization quality or its response stream.

Run the experiment from the repository root with a resident-enabled build.

```sh
export PAL_NATIVE_MODEL_BUILD="$PWD/build/native-release" PYTHONPATH="$PWD/python:$PWD"
cmake --build "$PAL_NATIVE_MODEL_BUILD" -j4 --target native_closed_wire_checkpoint_driver native_model_projection_driver pal_model_openai_response pal_model_anthropic_messages
.venv/bin/python -m pytest -q tests/isolated_demo/developer/test_native_lr_projection.py -k 'satellite or closed_responses'
.venv/bin/python -m tests.isolated_demo.developer.benchmark_closed_wire "$PAL_NATIVE_MODEL_BUILD"
```

Local Linux x86-64, Clang 19 Release. Each pair lists full IR first and
wire plus satellite second. Medians of eleven alternating fresh-process
runs with warm filesystem caches. Bytes sum both journal write receipts,
including both head writes. Times in milliseconds.

| Workload | Bytes written | Two saves | Journal read | Materialization |
| --- | ---: | ---: | ---: | ---: |
| Short | 3202 / 3969 | 1.14 / 1.31 | 0.97 / 0.97 | 0.105 / 0.034 |
| 128 tool calls | 64820 / 88332 | 3.62 / 4.72 | 2.87 / 2.38 | 0.844 / 0.461 |
| 400 KB repeated ASCII | 403201 / 403974 | 3.56 / 5.07 | 3.60 / 3.50 | 1.269 / 1.196 |
| 300 KB escape-heavy UTF-8 | 303201 / 453974 | 3.07 / 5.78 | 3.15 / 4.09 | 1.065 / 1.417 |

The long input repeats a space and “the” 100,000 times. Token counts
were not measured. Each long case owned only 78 bytes of extra archive
text. Escaping quotes, backslashes and newlines expands the wire itself.
The save timer excludes stdin parsing and shape capture. It includes
decoding and checking the original segment for the wire writer. The IR
writer already receives serialized messages. Materialization starts at
snapshot decoding and ends with decoded message batches or sealed chunks
and their index. It excludes subsequent request generation.

In a separate loopback run, ten paired full/reuse generation CPU medians
were 0.160/0.097, 0.767/0.098, 1.944/0.101 and 1.381/0.100 ms in table
order. This measures the existing warm prefix path including loopback
processing. It estimates the work a restart could avoid. Ordinary warm
turns already reuse their prefix. Do not add these CPU times to elapsed
journal timings or extrapolate them to provider latency.

Whole reader process profiling, including startup, before the final
writer-only indexing adjustment. Valgrind counts cover all allocations.
RSS is the median sampled Linux process high-water mark over nine runs.
Perf user instructions are five-run means including the unprivileged
launcher. Small RSS differences are inconclusive.

| Workload | Allocations | Peak KiB | Million instructions |
| --- | ---: | ---: | ---: |
| Short | 9444 / 9312 | 15132 / 15012 | 27.9 / 27.8 |
| 128 tool calls | 46878 / 29478 | 16148 / 16040 | 75.4 / 64.6 |
| ASCII | 9478 / 9333 | 16816 / 16652 | 89.9 / 89.8 |
| Escape-heavy | 9478 / 9333 | 16428 / 16828 | 83.0 / 106.2 |

#### Encoder-issued receipts across four shapes

The driver now loads the sibling shape image through the optional
`pal_model_closed_receipt_v1` entry. It checks the descriptor size, ABI,
shape and layout before encoding. The ordinary append operation runs
once per message on a common draft. The host owns the bytes and item ends
from `closed_run`. They remain provisional until the encoder returns
matching message positions. The last capture deliberately releases the
library before indexing and writing the journal. An independent request
through the ordinary model service supplies the byte oracle.

The closed-wire fixture also covers checkpointing before the newest
assistant reply has appeared in a later request. The last transaction
can include one deferred IR batch alongside the committed wire prefix.
After restart only this batch needs encoding. The recovered prefix
remains immutable. A rejected tail cannot produce a shorter request.
Archive staging consumes the deferred IR directly and includes it once.
A provider replay block in the tail refuses this experimental projection
while preserving the cold record and archive. Never remove replay to
obtain a receipt.

These are isolated journal tests. The resident continues to persist IR.
The measurements below predate the switch from compiling converters
into the probes to loading the actual images.

Only the checked and receipt modes form a matched timing pair. Both take
only authored segments and conversation fields. Checked mode parses
each emitted item to verify the join. Receipt mode uses source positions
directly. No external wire, positions or precomputed facts are required.
The derived journal sizes, indexes, archive and assembled request agree
for the Responses fixtures. The IR writer starts with serialized
messages, so its timing excludes shape encoding and IR export.

Clang 19 Release, 17 alternating fresh processes per mode, medians.
Each pair lists checked / receipt. Save time includes IR decoding, real
shape encoding, index generation and both journal commits.

| Responses workload | Index generation µs | Two saves ms |
| --- | ---: | ---: |
| Short | 72.8 / 52.8 | 1.36 / 1.33 |
| 128 tool calls | 1263 / 905 | 5.20 / 4.92 |
| 400 KB ASCII | 1544 / 74 | 6.54 / 5.11 |
| 300 KB escape-heavy UTF-8 | 1547 / 68 | 6.97 / 5.48 |

All four shapes passed full-request byte comparison across all four
workloads. The other shapes only have receipt mode. Their 400 KB two-save
medians were 4.95 ms for Gemini Interactions, 5.28 ms for Anthropic
Messages and 5.12 ms for Chat Completions. These numbers do not establish
relative speedups over those shapes' production checkpoints. In the
same run the serialized IR writer took 3.81 ms. The remaining writer
cost and wire expansion for escaped text still matter.

Run the new probes with the production images available in the same build.

```sh
cmake --build "$PAL_NATIVE_MODEL_BUILD" -j4 --target native_closed_wire_probes native_model_projection_driver pal_native_shapes
.venv/bin/python -m pytest -q tests/isolated_demo/developer/test_native_lr_projection.py -k 'satellite or closed_responses'
.venv/bin/python -m tests.isolated_demo.developer.benchmark_closed_wire "$PAL_NATIVE_MODEL_BUILD" --all-shapes --repeats 17
```

Scope is deliberately small. Each closed block starts with a user
message and ends with an assistant response. The probe rejects replay,
images, unsupported part ordering and appends that merge into a previous
row. Chat groups calls in an assistant item. Messages can also group
multiple tool results into one user item, so references include the
nested content index. The Messages probe seals an otherwise amendable
last assistant row under an explicit next-user constraint. It refuses
reuse against a non-user tail. Open seams, preambles, provider-specific
policies, markers and continuation state remain outside the experiment.
Only Responses exercises the full outbox failure/retry and summary tests.
The other shapes compare restored request bytes and staged archive rows
with their independent oracles. No resident adoption is implied.

### Warm handoff and frozen history ownership

The model host has a single lane-local exchange slot. Only the Responses
HTTP shape publishes plain closed input with normalized cache envelopes.
The slot carries sealed upload pins, the input contract version, thinking
level, source binding and ordered immutable slice identities. It carries
no append authority. An endpoint can use it only when its catalogue admits
the source, the frozen ranges match exactly in order, and target message
validation succeeds. A compatible destination rebuilds the request root,
the active input and any new suffix. The optional PAL_TRACE_CLOSED_INPUT
diagnostic checks storage identity after packing. It logs counts only.
Marker projections, suppressible suffixes, effort changes, native compact
windows and socket continuation stay with their existing projection owners.

The live slot is disposable. Durable recovery still uses IR. Removing IR
from a closed cut requires replacing slice identity with an authenticated
cut and range identity. Keep a lossless record of any data that the wire
projection dropped or normalized, including original archive facts and
artifact references. A byte offset can recover a verbatim field, but
cannot recover omitted fields. Semantic compaction also needs a readable
source when the destination has no decoder for the old wire contract.
Do not retire an old decoder while checkpoints still depend on it. Keep
open turns in typed form until both rails can publish the new cut together.

### Resident round checkpoint pins

The queued round path in MemoryCheckpoint captures canonical MessagePack
message runs separately from the changing cursor, turn header and array
length. History can reuse a run only when MessageSeries proves that the
whole previous prefix still consists of the same immutable leaves. A
matching turn ID, message ID, length or token alone grants no reuse.
The FF storage task owns the detached header and immutable byte pins. It
assembles the ordinary bounded delta on the storage lane. The joined save
can use the same prefix before discarding it. A flush also releases the
owner cache. Only the existing queue and barrier receipts advance durable
state.

Multiple changed turns, missing reference inventories on unchanged rows,
and reference-bearing messages retain the original inventory and capture
path. Snapshot proofs, rebase and background acknowledgements retain
their ordinary join requirements. No provider-specific payload is needed
for recovery. This preserves the authenticated journal format, including
fields omitted by model projections. The model wire receipt experiment
remains separate.

Set PAL_TRACE_ROUND_PINS=1 for capture counts only. The queued_path flag
reports the capture path before admission. A trace line is not a write
receipt. Set PAL_DISABLE_ROUND_PINS=1 to use the conventional encoder
throughout a process. The native_round_pin_test fixture checks detached
pin lifetime, exact bytes across the 16-message array header change,
replaced leaves under identical IDs, and retained references.
