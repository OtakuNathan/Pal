# Native ownership sweep

The development source remains the compact native branch. This audit
distinguishes access authority from lifetime ownership. A Lease cannot
replace a strong lifetime pin merely because a referent is immutable.

## First completed batch

- The host's recovery owner is a non-reused strong value identity. The
  cold mint exhausts explicitly; it cannot wrap or identify a host by a
  recycled address.
- The single final Drain lives in a uniquely owned host slot. Lower
  callbacks carry only the owner continuation; the exact pull join still
  precedes close and executable-image collection.
- Cache retirement uses bounded owner slots with an incarnation ticket.
  The state and concrete completion are unique; FF continuations copy
  only the ticket. The first refusal and partial accounting survive
  continuation refusal. Access to the slots is scoped through OwnerCell;
  neither an iterator nor a raw slot pointer is returned.
- The three wire/marker writers receive exclusive bare Lease handles to
  their request-local sinks. Immutable upload pins still transfer genuine
  independent lifetime. The Anthropic span index consumes a read Lease
  and returns only owning facts, not draft pointers.
- No provider protocol, generation topology, transport contract, or
  external model ABI was changed by these ownership changes.

Verification on the coherent development build: the recovery/retirement
and marker focused regressions, the full native CTest suite, and the
standalone shape build with Lease checking explicitly enabled. The
checked build verifies the same production image descriptors and the
pinned offline corpus.

## Remaining ownership classes to inspect

1. Synchronous parser and local transaction helpers; reference members
   are candidates for bare Lease handles with non-escaping callbacks.
2. Mutable completion receipts and bridges: keep one owner slot and
   transfer exact completion tokens rather than clone task ownership.
3. Resident publication: atomic shared_ptr is not lock-free on the current
   libstdc++ build. Publication must retain coherent revision/status
   semantics, including queries after stop; do not substitute an unsafe
   raw pointer, seqlock over nontrivial C++ objects, or pretend Lease
   provides a waiting mutex.
4. Immutable sealed IR/batch/replay pins, generation executable pins,
   transfer-owned upload fragments and cross-thread port lifetimes.
   These really may outlive the current owner generation. Replacing
   them requires an explicit retained-generation reclamation contract
   and joins, not a reference or a bare Lease. Keep the existing lifetime
   proof until that replacement is verified.
5. Mandatory STL iterator/OS/FF/Portal callback signatures and local
   synchronous implementation borrows: review for escape rather than
   count reference tokens alone. Do not introduce unnecessary copying
   of frozen L or provider replay to erase syntax.

The sweep is ongoing; this document is not a claim of repository-wide
ownership completion.

## Second completed batch

- Canonical JSON scalar/SIMD and reference SAX lexer carry exclusive bare
  sink authority rather than a stored reference. Their public synchronous
  scanner ABI and the required foreign SAX callbacks retain their existing
  signatures; no token or callback escapes.
- The execution session transaction owns a Lease to the map; read probes
  return detached facts, and commit callbacks consume preallocated map
  nodes. No session reference or map iterator escapes.
- The synchronous model host boundary now uses a fixed-capacity owner-owned
  reply pool. An FF MPMC queue transfers available slot credits; the owner
  uses a one-shot incarnation permit and FF SPSC queue to move a typed
  inline result. The caller returns the credit after taking the result.
  No shared_ptr reference count, per-call result allocation, raw caller
  stack borrow, or blocking operation on an FF owner is introduced.
  The synchronous compatibility caller alone waits on a lane-lifetime
  semaphore. Native BP/Portal continuations continue to suspend and resume
  without using this boundary wait.
- The reply pool reports non-admission if the bounded pool is exhausted. Queue
  contention alone is not reported as exhaustion: an explicit credit
  protects each FF queue transfer. It never silently falls back, reuses an exhausted
  incarnation, or authorizes a stale callback.

The independent reply-slot driver validates capacity, rejection/reuse,
move-only results, and 12,000 transfers with four callers. Actual TLC
`BlockingReplyOwnership` exhausted 1,936 distinct states with no error,
checking exclusive ownership, publication authority, and no early credit
return. This models the FF queue/permit resource protocol, not a new
business state machine. The full native CTest suite and 393 related
pytest checks passed on the coherent development build.

## Third completed batch

- The synchronous journal compatibility path now reuses the FF reply
  slots. Its resident asynchronous journal path is unchanged: it already
  submits an owning command and consumes a typed SPSC receipt.
- The execution file awaitable receiver stores only the lane and the exact
  reply ticket. The lane's Lease-protected context slots own the file
  work, including preview/reap/sweep/capture context; settlement consumes
  that context before the result is moved to the caller. The FF blueprint
  still suspends the owner rather than blocking it. The remaining
  synchronous external command boundary has a separate bound of at most
  256 callers, in addition to the existing logical credits. Rejection
  returns the original typed full/closed result and releases the credit.

All 71 execution/logical/snapshot checks and 40 journal/snapshot checks
passed. Native CTest: 54/54, including the concurrent reply pool test.

## Fourth completed batch

- Resident publication has one writer-owned reusable slot set. Readers
  claim a slot, recheck the published identity, read through a shared
  Lease and return an owning snapshot. The owner never waits on readers;
  publication can grow the slot set when all retired slots are pinned.
  No atomic shared_ptr or copied shared lifetime control block remains
  in the publication path.
- HTTP pool state now has a sole owner. On wrapper retirement, the
  last outstanding libuv close callback consumes the transferred owner.
  Shape pull receivers own their one-shot callbacks directly. JSON
  exchanges are owned by an auxiliary registry or the access run, with
  callback delivery by operation identity; unresolved joins quarantine
  the admission rather than masquerading as quiescent.
- Corrected the FF boundary pool's contention handling: an explicit
  available credit precedes the free-index queue transfer. Only the
  synchronous compatibility caller can wait for that transfer.

Actual TLC PublishedSlotSafety completed 3,019 distinct states, with no
error. The publication driver exercises concurrent readers and 20,000
publications under Lease checking. The reply/gate drivers passed 100
consecutive runs, followed by 55/55 native CTest; 373 shape/auxiliary/
access tests passed (8 skipped), and the standalone Lease-checked shape
suite passed 6/6. Valgrind reported zero errors and no definite,
indirect or possible leaks for the HTTP pool, publication and blocking
reply drivers. These are focused driver results, not a whole-service
leak-freedom claim.

## Fifth completed batch

- WebSocket transport state has a single unique owner; staged FF ports
  are lane-checked non-reusable value identities, not a shared state
  handle. Revocation is synchronous; on wrapper destruction the last
  joined libuv handle takes the retired owner. A stale port cannot
  submit into a replacement connection even before old handles join.
- Resident admission and timer cancellation compatibility calls use
  the same exact boundary reply slots. Owner-local callbacks never wait.
  The timer registry now contains the sole record; arm commands,
  deadlines and due-callback FIFO entries carry only the accepted ID.
  Settlement moves the receiver out before calling it, and a late arm
  of an already settled ID is inert. Existing Jacquard timer operations
  and disposition rules are preserved.
- FF model host invocation receivers that need a noexcept copy now use
  incarnation-stamped, reusable owner slots for their move-only
  continuations. The handler is taken before re-entering model code;
  the previously direct noexcept-copyable path remains direct. The
  slots grow only with peak concurrent move-only invocations, not the
  number of requests.

Verified local native CTest 55/55, 109 timer/model/access regressions
(8 skipped), 33 WebSocket port tests with actual driver paths, and
zero Valgrind errors/leaks for the WebSocket staged-port retirement
driver. Jacquard generated-relation checks and actual TLC timer and
WebSocket ownership suites passed, including their expected mutant
counterexamples.

## Sixth completed batch

The API-key binding context now owns its one credential-read transaction
in an inline optional. Acquisition returns an owning release command,
and the terminal receipt consumes the transaction before publishing the
authorization result. The FF callbacks carry only the explicit Portal
context and its terminal token; they no longer allocate a shared
optional handler or a shared ReadRun. The physical release and binding
Jacquard transitions remain unchanged.

35 API-key/access/model regressions passed against the final direct
receiver build. Actual TLC ApiKeyAccessSafety exhausted 72 distinct
states without error.

## Seventh completed batch

The HTTP and WebSocket compatibility bridges now use the same ticketed
FF boundary reply pool as execution, resident admission, and model host.
Their owner-held entries contain exact value tickets (including multiple
close waiters), not shared result objects. The registry exclusively owns
each exchange/connection entry; lower delivery holds its one-shot
receiver credit. The generated pull/operation phase fences retirement
while the receiver is outstanding, and the physical credit must return
before entry destruction. The wake handle remains pinned until every
entry joins. Shared bridge **state** still legitimately pins the queued
ingress tasks and the wake-close callback across wrapper destruction.

79 HTTP/WebSocket regressions passed (2 skipped), and native CTest 55/55.
The generated bridge-relation and TLC safety/mutant suites passed for
both transports.

## Eighth completed batch

- Observation storage now belongs solely to the consumer registry. A
  producer receives a typed, exact SPSC completion capability. Taking
  the notification does not imply the producer has finished touching
  the channel: its final access release-publishes the ticket. Close
  transfers an unjoined channel to the same consumer's retirement list;
  only an acquire observation of the consumed ticket permits reclaim.
  No consumer or FF callback jointly owns an observation object.
- Subscription assembly continuations carry only copyable Portal
  completion tokens, owner identity and exact tickets. Generate and
  quota-failure payloads live in reusable owner slots, are taken before
  reentry, and never hold their own Portal callback token. This avoids
  a handler/context ownership cycle.
- All project-owned production `std::forward` calls were removed:
  one-shot handlers, projections and scoped readers consume owning
  values. Compact replay inputs and raw Responses projections now
  use explicit read Lease handles, not reference_wrapper. Metadata
  projection no longer exports JSON pointers; it returns typed scalar
  facts or scoped Lease results. Identity comparisons still prove
  selection preserves the original immutable field storage.

Exact development CTest 55/55, 513 focused regressions passed (8 skipped),
and four independently linked shape images plus the offline corpus
passed the Lease-checking profile (6/6). ObservationReclaimSafety
verified 94 distinct states; removal of the exact final-access gate
violated ReclaimedAfterAccess. The new resource models and negative
reclaim witness are included in the native model formal runner.

## Retained access and lifetime obligations

The following are not equivalent to a mutable DTO held by several tasks.
They remain explicit exceptions to the no-shared-mutable-state rule,
rather than being disguised as a raw borrowed pointer:

| Category | Current owner and reason |
|---|---|
| `ir::Ref`, batch and message series, assistant preview tree, replay/compact marker, immutable budget segments and history evidence, upload chunks, diagnostic frames | Independently sealed immutable values can be retained by several history generations, provider requests, Python capsules and diagnostic readers after the originating projection is retired. They also support exact identity tests. A Lease alone cannot keep their bytes alive; replacing them requires changing the seal/reclamation and public value contracts, not copying L or replay on each request. |
| Registry `BoundService` / `BoundInvocation` and Portal service adapter contexts | Prepared, retired and in-flight invocations pin executable image and concrete context through callback return, including inline completion and detach. Removing these pins would change the plugin ABI and generation retirement proof. |
| `IoPorts`, host HTTP/socket/storage/secret capabilities, auth decorators, bridge wake state | Long-lived typed ports can be retained independently by multiple model images; an accepted task or libuv close can outlive the wrapper. The single-owner physical pool/connection, exchange, timer, callback argument and receipt state behind these ports has already been separated. |
| Subscription `AccessRun` | The remaining run pin explicitly keeps the secret transaction and refresh continuation alive across independent Portal and HTTP callback frames. It is not the erased FF optional-handler adapter (removed). To eliminate it too requires a separate owner/terminal-token transfer contract for the physical secret + HTTP refresh program, without creating a self-owning Portal completion cycle or losing a release/commit receipt. |
| Resident revocable `ReceiptRoute`, foreground runtime | Late external callback ingress may outlive a stale operation or the runtime hub's receiving wrapper. The route is fenced and revoked before owner destruction; foreground is independently held by Python and resident until join. |
| Synchronous `MessageView`, `MetadataView`, `MessageSlice::View` | Zero-copy, pinned, immutable, non-escaping ranges. Field-level reads return owning results through scoped read Lease; paired hot views can inspect the same seal simultaneously. Minting independent Lease roots over the same data or copying the entire frozen prefix would not be correct ownership improvements. |
| Remaining stable injected port/observer, libuv/FF owner and scoped guard members | Foreign ABI or owner-scoped RAII capabilities whose lifetime is already bounded by explicit join. An exclusive Lease would be false authority where the same libuv/FF/Portal facility serves several independent producers. |

The source-line count for standard shared/weak ownership spelling fell
from 307 at e6142d19 to 222 in the current working source. This is an
audit aid, not an allocation, leak, or performance measurement. The
only reference_wrapper spelling left is the OwnerCell prohibition
trait. There are retained hot view members and externally owned port
references; this is not a claim of literal zero C++ reference tokens.

## Dynamic-image Lease boundary correction

The independent full-core checking profile exposed a real dependency
defect after the compact and human builds had passed all ordinary tests:
the old header-only Lease disposer consulted the receiving image's
provenance registry (and potentially its slab) when a moved proxy was
finally released. GDB located the abort in the assembly's EndpointConfig
destruction. A separate Lease worktree, without modifying the user's
dirty main checkout, reproduces the old failure with two hidden
RTLD_LOCAL images and fixes it in the origin-disposer commit 8491399.
The follow-up f99738a gives unloadable images an explicit no-TLS-cache
allocator profile: otherwise the TLS cache destructor would keep the
image resident even after dlclose. The checked registry in such an image
is actually destroyed once all roots have joined. Both checked and
release DSO tests prove bidirectional transfer, final disposal, and
RTLD_NOLOAD retirement; all five Lease tests passed, and both DSO tests
report zero Valgrind errors/definite/indirect/possible losses.

The Pal dependency pin is now the exact local Lease revision
`f99738a73fdfef0fcd3684b6e63e746273283345` on
`fix/dso-lineage-disposal`. No remote publish was performed; consumers
must have that revision locally until the two repositories are published.
Every hot-loadable model image opts into the unloadable allocator mode.
The common strategy descriptor returns the originating image's read
authority rather than a raw policy address, and static hook/factory
policies each retain one root and distribute copies. The test image
keeps the strategy Lease through overlap of the old and new generations.
This avoids independent lineages over the same static object. Model
module/host ABI is 78, IR shared-library soname is 20; old images must not
be mixed with the new host. Both release and checked builds must use the
same dependency revision, and an image's code must remain loaded until
every transferred Lease is joined.

The full checking profile also caught an independent recovery borrow:
two root temporaries in one conditional can both live to the end of
the full expression. The recovery acceptance path now validates and
checks freshness through copies of one read lineage, released before
moving the fragment. The checked recovery/strict/access/history
regressions passed (189 tests), in addition to the full checked CTest
and 22/22 endpoint matrix on the corrected image ABI.

## Subsequent read-capability batch

Provider counter extraction, required counters, normalized usage folding,
and Gemini reporting admission/identity/object/diagnostic interfaces now
accept read Lease values. The accumulator retains owning scalar/diagnostic
facts only; JSON is not copied by introducing access authority. Missing
Gemini report fields are skipped rather than represented by two aliases
of one static absent JSON sentinel. The checked driver explicitly reuses
one counter lineage for validation and accounting and exercises absent
report fields. Full checked native CTest 55/55, plus 337 provider/SDK/
auxiliary regression tests (8 skipped); the new focused driver passed.

This does not replace the pinned MessageRange/MessageView storage model:
a frozen batch needs one stable read authority and derived indexed views
to remove those remaining reference members without per-message pins,
extra allocations, or independent overlapping roots.

## Sealed message batch authority

A MessageBatch now has one stable immutable vector and one shared read
lineage owned by its seal. Copying an actual lifetime pin does not mint
another root. Frozen MessageSlice views contain value coordinates and a
batch pin, rather than a reference to the source slice; their ranges
carry the same read authority and retain the exact underlying seal.
Shape projections, accounting and recovery paths now pass sealed batches
to these ranges directly, rather than converting them to unpinned STL
vector borrows. No message/JSON payload is copied. The local STL span
and iterator representation remains valid only within the retained
range. The public IR/host image ABI is now 21/79 respectively.

Checked native CTest 55/55 and 479 IR/history/provider/shape regressions
passed; the range-composition fixture checks overlapping raw/model
selections preserve storage, and verifies the range survives retirement
of its originating slice and releases its final seal pin.

## Message and metadata projection authority

MessageView no longer stores references to its parts, ID, semantic kind
or replay; MetadataView no longer stores a JSON reference. Sealed message
projections retain their batch and index, and metadata and replay access
is performed inside the already-established batch read lineage. Local
unsealed values instead use a scoped owner-local read Lease; those views
must not outlive their local value. Parts and text remain bounded STL
views under the retained message projection. They are not independently
owning, and must not escape the projection's lifetime.

The range's transform functor now retains the seal itself without a
second copy of its Lease handle. A detached message projection carries
a real lifetime pin, so it can outlive its originating range. This costs
a seal pin copy, not a new access root or per-message allocation. In
particular, replay reads produce detached status/scalar/owned results;
only provider policies deliberately requiring an owning recovery proof
copy the selected replay/parts. Raw/model storage identity checks compare
addresses inside pinned scopes without publishing those addresses.
No new state-machine topology was introduced.

Exact checked build: native CTest 55/55, IR/history/provider/shape
regressions 479/479. Range-composition tests verify overlapping
projections, retirement of the original slice and range, and final
reclamation. Valgrind of the checked range-composition driver reported
zero errors and zero definitely/indirectly/possibly lost bytes
(200 bytes still reachable at process exit).
