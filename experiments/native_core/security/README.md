# Native secret envelope mechanism

The existing deployment secret store and the offline Python control tools
must remain interoperable. The native envelope codec implements the
[Fernet v0x80 format](https://github.com/fernet/spec/blob/master/Spec.md)
using OpenSSL's authenticated MAC, random IV and padded AES-CBC operations.
It validates the complete authenticated token before decrypting; invalid
version/encoding, invalid MAC and invalid ciphertext are distinct from
successful empty plaintext. It never returns secret material on failure.
The key is a unique, move-only owner with best-effort explicit cleansing
of its local buffers; this is not a claim that all callers, third-party
allocators or OS memory are erased.

This is a provider-neutral local storage mechanism. It has no OAuth,
request, model or endpoint knowledge. No live secret record is accessed by
its tests. The real file lock/transaction owner and model-specific access
policy are subsequent integration stages.

The established 16 MiB default limit remains unchanged for the secret
store. The archive outbox explicitly selects a larger bound derived from
EVP's integer-sized cipher/Base64 interfaces; this avoids inheriting the
smaller secret-document policy for a valid archived L. The archive
master-key purpose and Fernet envelope remain compatible with the
portable codec. The tests use only private synthetic fixtures.

## File transactions

The native transaction uses the existing `secrets.json.lock` file fence,
and validates every encrypted record before admitting any read or write.
A private, fixed bound limits the input document. Legacy hostname-key and
plaintext entries are migrated to the current key under that same fence;
an unreadable entry prevents any overwrite. The owner never receives an
unverified record. The transaction contains encrypted values and exposes
only the explicitly selected record through its typed API.

Final updates consume the unique transaction. Native publication creates
an exclusive 0600 temporary file, writes and syncs the encrypted document,
atomically replaces the secret file, then syncs its directory. A
post-rename synchronization failure returns uncertain, not committed.
Unchanged valid encrypted entries are retained byte-for-byte. The
nonblocking acquisition reports contention; a future async owner will
queue/retry acquisition without blocking its model execution lane.

## Async owner port

The generic SecretIo command contract transfers typed record/reference,
commit or release values via a Portal invocation. One owner maintains the
single open file transaction and a bounded FIFO of pending acquisitions.
Commit/release is admitted against the exact current monotonic identity;
a stale command cannot unlock another caller's record. Each disk
operation is a constexpr FF/libuv work awaitable. A uniquely owned file
state lends a shared-decorated exclusive Lease to precisely that one
worker and reacquires it only after physical join. An external writer
fence can be waited for with a caller-specified bounded duration and
FF-managed libuv timer; neither the model loop nor a worker is blocked
waiting for the lock.

The generated SecretFileLanePhase relation governs acquire, physical
settlement, contention delay and exact release/commit. Its guarded TLA+
model checks credit, held identity and physical results. The queue and
cross-process compatibility are separately exercised in the C++ driver.

## Resident deployment master key

The mapped journal and archive outbox bind the existing
`data/security/runtime_state.key` directly in native C++. Portal
constructors carry only the runtime root and admission mode; no
master-key bytes are returned to or supplied by Python on these
selected paths. The on-disk 32-byte random key encoded as URL-safe
Base64, purpose separation and existing Fernet/journal formats remain
unchanged. The owner provides explicit existing-only, create-if-pristine
and empty read-only journal policies.

A missing key with existing mapped/legacy resident state or encrypted
archive inventory refuses. Creation writes an exclusive 0600 temporary
file, syncs it, installs the final name with a no-replace hard link
shared with the portable creator, joins directory synchronization and
authenticates the winning file. A losing concurrent creator cannot
rotate the winner. No key or directory is created by an empty read-only
inspection. These are resident-domain checks; sidecar-owned checkpoint
stores and their existing key APIs are not read or migrated here.


## Passive searchable archive masking

The detached archive projection applies both historical snapshot-hint
formats and credential masking in C++, before its Portal row receipt.
The native readonly copy does not change or redact the encrypted recovery
source. The policy recognizes the same credential patterns as the
portable archive, including nested JSON-escaped diagnostics. PCRE2
patterns are compiled once, with per-call match storage and explicit
resource limits. The build-time portable Unicode oracle determines
whitespace, word and digit ranges independently of the system PCRE2
Unicode version. A pattern/UTF-8/limit refusal returns no partial
searchable rows or input text in the diagnostic, and checkpoint recovery
bytes remain independently available. In particular, an unrepresentable
nested isolated UTF-16 surrogate is refused; no malformed scalar is
silently serialized. The masking is recognizable-pattern protection,
not a universal proof that an arbitrary string contains no secret.

The library is built with exceptions disabled on GNU/Clang. The
portable Python masking code remains the differential oracle for the
legacy branch. No runtime Python call or new lifecycle state machine
is required by the native masker. See the dependency README for PCRE2
build requirements.
