# Artifact ownership

The Artifact facade owns the existing scope, TTL, representation and
managed-file processing policy. The metadata storage contract is
`ArtifactRepository` in the portable runtime.

The installed tool facet loads `_pal_artifact_metadata.so` only from
the CLI's paired installation. The Portal module exports the read and
write contracts from `live/artifact_export.def`. It has no resident,
model, or Bunshin bindings. The Python adapter admits both factories
before touching the runtime database. The plugin provisions missing
tables on a short-lived private connection. Each mount then opens the
native owners on its own database path. A failed admission aborts the
mount. No operation consults a global ORM binding.

- `artifact/read_repository.hpp`: fixed SQLite read-only database queries,
  owning typed row receipts, no attachment file access.
- `artifact/write_repository.hpp`: six fixed metadata mutations and version-2 retirement receipts, each with
  transaction, receipt and commit/rollback extent. Upsert returns the
  row observed within the same transaction and preserves the original
  creation timestamp unless explicitly changed.
- `retirement_phase.inc`: Jacquard topology for one retirement attempt.
  The Native repository publishes a pending tombstone before the existing
  physical cleanup callback. A failure retains the exact pending debt
  and diagnostic. Completion matches the exact persisted receipt and
  removes representation and hot metadata atomically with the terminal
  tombstone. It never deletes a file itself. Retry creates a fresh
  pending receipt rather than reusing a stale completion. Run
  `experiments/native_core/spec/check_artifact_retirement.py` with the
  pinned Jacquard checkout and TLC jar to verify generated conformance,
  bounded safety and expected mutants.
- `NativeArtifactRepository`: resident Python facade converting DTOs only.
  `NativeReadOnlyArtifactRepository`: separate role facade without
  mutation authority. Role database mounts and scope/TTL checks remain
  unchanged.

The selected repository preserves the existing storage tables, managed-file
references and lifecycle semantics. It does not replace file processing,
live Native human attachment ingestion/protection, or the rest of the
Resident composition. No model tool registration or execution authorization
is provided by the metadata owners.

The installed tool facet publishes the Artifact port per registration
generation. Browser borrows that port for screenshot import and custody.
A rejected candidate cannot change a live callback. Reload refreshes
the plugin implementation while retaining shared repository and DTO
identities. See the [resident binding contract](../../../experiments/native_core/bootstrap/README.md)
and the installed Chromium case in `tests/test_native_browser_tools.py`.
