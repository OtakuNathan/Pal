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

The independent Native Resident may bind the existing SQLite provider's
review facet through `native_review_facade`. Native selects the exact
committed generation and owns the nine-value embedding configuration.
One scoped provider operation opens that existing repository on the FF
worker, checks its binding and delegates to the existing provider
receipt or atomic batch method. A read-only receipt lookup cannot
provision missing storage; a generation change or forgotten source
refuses the operation. The provider receives only already authorized
batch requests; Native Review owns approval and settlement. The
provider's projection dependency is now an explicit
`L3ProjectionPort`, not a concrete MemoryService. The review-only
facade has no L2 owner and does not implement recall or removal effects.

The built-in SQLiteVec L3 plugin 0.1.1 also declares its actual Native
physical Memory contribution in `plugin.toml`. Installed Native
composition observes that declaration and the desired enabled/removal
state under the same runtime/package lease as the resident. It binds
the committed provider to the existing `native_review_facade` without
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
