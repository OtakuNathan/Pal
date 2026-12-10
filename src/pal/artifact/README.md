# Artifact ownership

The Artifact facade owns the existing scope, TTL, representation and
managed-file processing policy. The metadata storage contract is
`ArtifactRepository` in the portable runtime.

The selected Native startup cold-admits both versions of the Portal
metadata repository and injects its callable factory into the existing
built-in Artifact plugin. The factory is resident-owned and remains
valid across plugin import generations; the plugin must not compare
its local, reloaded class identity. Database admission occurs against
the exact configured database after provisioning, without creating a new
schema or choosing a per-operation fallback.

- `artifact/read_repository.hpp`: fixed SQLite read-only database queries,
  owning typed row receipts, no attachment file access.
- `artifact/write_repository.hpp`: six fixed metadata mutations, each with
  transaction, receipt and commit/rollback extent. Upsert returns the
  row observed within the same transaction and preserves the original
  creation timestamp unless explicitly changed.
- `NativeArtifactRepository`: resident Python facade converting DTOs only.
  `NativeReadOnlyArtifactRepository`: separate role facade without
  mutation authority. Role database mounts and scope/TTL checks remain
  unchanged.

The selected repository preserves the existing storage tables, managed-file
references and lifecycle semantics. It does not replace file processing,
live Native human attachment ingestion/protection, or the rest of the
Resident composition. No model tool registration or execution authorization
is provided by the metadata owners.
