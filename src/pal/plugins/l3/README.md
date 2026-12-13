# plugins/l3

Owns:
- built-in L3 stub providers

Does not own:
- L1/L2 runtime memory
- memory service orchestration
- provider selection and publication (owned by Memory)
- plugin loading beyond the L3 contribution

Exposes:
- `NullL3Plugin`
- `MockL3Plugin`
- `SQLiteFTSL3Plugin`

The SQLite vector backend validates generation-local embedding provenance against
the catalog and configured provider. Ordinary calls never retarget vectors in
place. Private migration preparation clears derived vectors before binding a new
profile; current generations with a mismatched profile retain basic reads only.
New vectors are indexed in their write transaction, and superseded versions leave
the index in the same transaction as retirement. Maintaining an existing index
must succeed before committing; row counts are not the authority for membership.

Bunshin borrows its workflow generation read-only. Embedding configuration comes
from that generation rather than the current resident configuration. Index
maintenance belongs to the generation writer; roles do not clone the database.

Generation binding initializes and validates a private replacement before
publishing its repository and embedding state under the backend lock. Retired
repositories remain owned across close failures and are retried at binding and
shutdown. Construction failure releases the unpublished repository's connections
and reader lease before returning the error.

## Native SQLite image

The built-in SQLite registration loads `sqlite_vec_l3.so` from the verified
bundle directory. Its `pal_review_image_v1` entry returns a size-checked
table compiled with the same C++ toolchain as the host. The mounted factory
holds a loader handle. Each admitted operation retains its own handle until
its reply is detached, so retirement cannot invalidate an in-flight call.
A missing or incompatible image refuses the mount.

The image owns the binding proof and exact `mem_ref` reads. It opens the
published generation read-only, takes the shared reader lock, validates the
required schema and checks the catalogue again before publishing a result.
Deletion markers take precedence over a live row or revision. Exact reads
return task and scope refusals without exposing the payload. They never
contact the embedding server. For free-text retrieval the same image
owns weighted FTS queries, short-text matching, topic lookup, document
loading and ranked fusion. The shared archive tokenizer supplies batch
terms. With physical language ABI 66, the image checks the generation and
profile before requesting an embedding. The host runs Ollama health and
embedding requests on the FF lane using the native HTTP pool. The image
stays pinned through completion, rechecks the binding and resolves vec0
neighbours against the selected generation. A failed probe is recorded
in retrieval diagnostics. No Python vector callback is involved.

Physical language ABI 67 adds asynchronous human index refresh. The storage
lane releases its read transaction before the Ollama batch. Under the
generation writer lock, the image rechecks the head, freeze, profile,
dimension, deletion markers and each queued revision. Changed rows are
skipped. Vector blobs, vec0 rows and queue status commit together. A
storage failure rolls the whole batch back. External providers retain the
Portal receipt contract.

ABI 68 reuses the same batch for post-publication migration. An FF work
item admits the journal row and prepares a detached batch. HTTP runs
on libuv. A second work item applies the result and reconciles the exact
journal row before exposing progress. Pause and interruption take effect
between joined batches. Catalogue reads use the same 250 ms busy timeout
as swap status. ABI 69 moves built-in mutations, review receipts, atomic
batches and private generation construction into the SQLite image. The
resident retains approval and journal ownership. The image checks source
revisions, replays exact receipts and rolls back conflicting writes.

ABI 70 also routes the offline embedding CLI through this image. It opens
a private generation, verifies the pinned digest on embedding calls and
tests representative retrieval before publication. Its one-shot libuv
loop belongs to the offline command. Published recovery needs no language
runtime. The Python archive tokenizer supplies jieba terms for rebuilding
text indexes.

Run `test_native_sqlite_review_image.py`, `test_native_ollama_codec.py`,
`test_native_memory_tools.py` and `test_native_memory_provider_lifecycle.py`
under `tests/isolated_demo/developer/` with `PAL_NATIVE_MODEL_BUILD` set to
the build directory and `PAL_NATIVE_CATALOGUE_LEGACY_ROOT` set to the
independent pinned checkout. Build `pal-native` and
`native_ollama_client_driver` with HTTP, language edge and tests enabled.

The built-in provider uses the native review image exclusively. External
physical providers can supply their own Portal implementation. Read-only
receipt checks cannot provision storage. A changed binding or a forgotten
source refuses the operation.

The built-in SQLiteVec L3 plugin 0.1.1 also declares its actual Native
physical Memory contribution in `plugin.toml`. Installed Native
composition observes that declaration and the desired enabled/removal
state under the same runtime/package lease as the resident. It binds
the committed built-in provider to `sqlite_vec_l3.so` without
constructing the old plugin's MemoryService lifecycle. Inactive
declared providers are not imported just because the declaration
exists. The legacy entrypoint remains available on the independent
legacy line; its data schema and behavior are unchanged.

In installed Native composition, explicit human `memory.attach` also
refreshes the enabled physical declaration view before binding a new
provider. The configuration worker reads declarations without importing
modules; the resident admits only exact existing mounted and pinned
lineages, and the physical mount imports only the selected provider.
Changing an observed plugin/module/version requires image retirement,
not a silently reused Python module. This does not install packages or
reload an existing interpreter module.

The independent resident's physical language ABI 28 adds a typed recall
operation to the selected provider factory. The operation captures a
generation and embedding configuration by value. The SQLite plugin checks
the committed binding before opening, after acquiring its reader lease and
before returning the result. It opens read-only, never provisions storage,
and returns hits and metadata for C++ projection. There is no L2 heat
publication. This read path does not refresh indexes or increment usage.
The operation alone does not advertise a tool or authorize mutations.

### Resident memory tools

With physical language ABI 30, declare `pal.plugins_builtin.memory.native_tools`
in the private root's `config/native_tool_providers.json` modules for read
access. Add `pal.plugins_builtin.memory.native_mutations` to publish the three
write functions. Both require a mounted provider and an existing committed
generation. Neither declaration is accepted on a role root. Declaring writes
without recall is a startup error. A declaration change takes effect on the
next resident start. Provider selection is resolved separately per invocation.

C++ prepares the typed action and arguments and owns the result, effect and
retry decision. SQLite handles durable insert and replacement with mutation
IDs. For deletion the native revision archive checks the selected generation
and provider inside the tombstone transaction. Physical cleanup requires the
committed tombstones. An unconfirmed write requires reconciliation, and a
known commit with failed cleanup or result delivery keeps its applied effect.

The native SQLite archive reader calls `pal.shared.text_search.archive_terms_facet` for a batch
of non-ASCII query and document search strings. It uses the same Jieba
dictionary and term rules as the existing index writer. The tokenizer
returns one term list per input string. Generation selection, query
construction, filtering, result order and presentation stay with the
native memory owner.
