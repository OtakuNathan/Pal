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
