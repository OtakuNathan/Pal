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
- The reply pool reports non-admission if a slot is unavailable, including
  queue contention. It never silently falls back, reuses an exhausted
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
