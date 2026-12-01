"""Typed Portal facade for the native FF resident journal owner."""
from __future__ import annotations

from pathlib import Path
from typing import Any, Protocol, cast

from pal.foundation.encryption import _load_or_create_runtime_master_key, _read_runtime_master_key
from pal.memory.persistence.contracts import EMPTY_HISTORY_CURSOR, HistoryCursor, NativeHistoryCapture, validate_runtime_snapshot
from pal.memory.persistence.journal_fence import HEAD_NAME, entry_exists, journal_fence, mapped_present
from pal.memory.persistence.journal_wire import JournalCode, MappedJournalError, WriteExtent, _pack_native, _unpack

Receipt = tuple[int, int, int, int, int, int, str, bool, bytes]


class Binding(Protocol):
    def status(self) -> Receipt: ...
    def read(self) -> Receipt: ...
    def save(self, snapshot: bytes, rebase: bool) -> Receipt: ...
    def reset(self, snapshot: bytes) -> Receipt: ...
    def save_history(self, shell: bytes, capture: bytes, rebase: bool) -> Receipt: ...


class NativeJournalModule(Protocol):
    PERSISTENCE_V2_ENABLED: int
    HISTORY_CHECKPOINT_DELTA_ENABLED: int
    def ResidentJournal(self, root: str, key: bytes, read_only: bool) -> Binding: ...


class NativeMappedJournalStore:
    def __init__(self, root: Path, module: object, *, read_only: bool = False, history_delta: bool = False) -> None:
        self.root = root.resolve()
        self.read_only = read_only
        module = cast(NativeJournalModule, module)
        try:
            enabled = module.PERSISTENCE_V2_ENABLED
        except AttributeError as exc:
            raise RuntimeError("native persistence requires a v2 journal-enabled extension") from exc
        if enabled != 1:
            raise RuntimeError("native persistence requires a v2 journal-enabled extension")
        if history_delta:
            try:
                history_enabled = module.HISTORY_CHECKPOINT_DELTA_ENABLED
            except AttributeError as exc:
                raise RuntimeError("native persistence requires a history delta-enabled extension") from exc
            if history_enabled != 1:
                raise RuntimeError("native persistence requires a history delta-enabled extension")
        with journal_fence(self.root, write=False) as directory:
            present = mapped_present(directory)
            legacy = entry_exists(directory, "resident_checkpoint.json") or entry_exists(directory, "resident_journal.jsonl")
        if present or legacy:
            master = _read_runtime_master_key(self.root / "data/security/runtime_state.key")
        elif read_only:
            # No key is created by a private inspection of an empty root.
            # If state appears, the zero key cannot authenticate it.
            master = bytes(32)
        else:
            master = _load_or_create_runtime_master_key(self.root)
        self._binding: Binding | None = module.ResidentJournal(str(self.root), master, read_only)
        self._history_cursor = EMPTY_HISTORY_CURSOR
        self.sequence = self.last_bytes = 0
        self.runtime_spec_hash = ""
        self._receipt(self._require_binding().status())

    def _require_binding(self) -> Binding:
        binding = self._binding
        if binding is None:
            raise MappedJournalError(JournalCode.UNAVAILABLE)
        return binding

    def close(self) -> None:
        # Resident shutdown calls this only after checkpoint tasks join.
        # Portal keeps any already-entered method receiver alive until return.
        self._binding = None

    def _receipt(self, value: Receipt) -> tuple[bool, bytes]:
        code, system, extent, cleanup, sequence, written, spec, changed, payload = value
        status, applied = JournalCode(code), WriteExtent(extent)
        if status is JournalCode.OK or applied is WriteExtent.COMMITTED or sequence:
            self.sequence, self.last_bytes, self.runtime_spec_hash = sequence, written, spec
        if status is not JournalCode.OK:
            raise MappedJournalError(status, extent=applied, system=system, cleanup=cleanup)
        return changed, payload

    @property
    def path(self) -> Path:
        return self.root / "data/core" / HEAD_NAME

    @property
    def history_cursor(self) -> HistoryCursor:
        return self._history_cursor

    def read(self) -> dict[str, Any] | None:
        self._history_cursor = EMPTY_HISTORY_CURSOR
        _, payload = self._receipt(self._require_binding().read())
        if not payload:
            return None
        restored = validate_runtime_snapshot(_unpack(payload))
        if restored["sequence"] != self.sequence or restored["runtime_spec_hash"] != self.runtime_spec_hash:
            raise MappedJournalError(JournalCode.INVALID)
        return restored

    def save(self, snapshot: dict[str, Any], *, rebase: bool = False) -> bool:
        self._history_cursor = EMPTY_HISTORY_CURSOR
        changed, _ = self._receipt(self._require_binding().save(_pack_native(validate_runtime_snapshot(snapshot)), rebase))
        return changed

    def save_history(self, shell: dict[str, Any], capture: NativeHistoryCapture, *, rebase: bool = False) -> bool:
        self._history_cursor = EMPTY_HISTORY_CURSOR
        changed, _ = self._receipt(self._require_binding().save_history(
            _pack_native(validate_runtime_snapshot(shell)), capture.payload, rebase))
        self._history_cursor = capture.cursor
        return changed

    def reset(self, snapshot: dict[str, Any]) -> bool:
        self._history_cursor = EMPTY_HISTORY_CURSOR
        changed, _ = self._receipt(self._require_binding().reset(_pack_native(validate_runtime_snapshot(snapshot))))
        return changed
