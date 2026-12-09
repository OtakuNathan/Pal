"""Typed Portal edge for one Native-owned offline embedding migration."""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from enum import IntEnum
import json
from pathlib import Path
from typing import Any, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.memory.native_embedding_journal import NativeEmbeddingJournalError


class Action(IntEnum):
    OPEN = 0
    PREPARE = 1
    REFRESH = 2
    RETRIEVAL = 3
    CLOSE = 4
    DESCRIBE = 5


# Exact C++ converter order: model, revision, processing, local URL,
# remote URLs, keep-alive, remote timeout, local timeout, cooldown.
ProviderConfiguration = tuple[str, str, str, str, tuple[str, ...], str, float, float, float]


Request = tuple[int, str, str, str, str, str, int, int, int, ProviderConfiguration | None]
Reply = tuple[bool, str, str, str, int]
Facet = Callable[[Request], Reply]
Wire = tuple[int, str, str, int, int, int, int, int, int, int, int, int, int, int, int, int]


class _Owner(Protocol):
    def resume(self, batch: int, facet: Facet) -> Wire: ...
    def migrate(self, patch_file: str, batch: int, facet: Facet) -> Wire: ...
    def upgrade(self, legacy_path: str, remote_only: bool, facet: Facet) -> Wire: ...


class _Module(Protocol):
    MEMORY_EMBEDDING_RESUME_ENABLED: int

    def EmbeddingMigration(self, root: str) -> _Owner: ...


@dataclass(frozen=True, slots=True)
class Receipt:
    stage: int
    record: dict[str, Any]
    error: str
    native_code: int
    system: int
    sqlite: int
    cleanup: int
    journal_extent: int
    recovered_guard: int
    recovered_marker: int
    snapshot: int
    reservation: int
    seal: int
    publication: int
    configuration: int
    declaration: int


class NativeEmbeddingResume:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._factory = bind_native_factory(
            lambda: ((declared.MEMORY_EMBEDDING_RESUME_ENABLED,), declared.EmbeddingMigration),
            (2,), "native embedding migration owner unavailable",
        )

    def run(self, root: Path, batch: int, facet: Facet) -> Receipt:
        return self._required(self._factory(str(root.resolve())).resume(batch, facet))

    def migrate(self, root: Path, patch_file: Path, batch: int, facet: Facet) -> Receipt:
        return self._required(self._factory(str(root.resolve())).migrate(str(patch_file), batch, facet))

    def upgrade(self, root: Path, legacy_path: Path, remote_only: bool, facet: Facet) -> Receipt | None:
        return self._decode(self._factory(str(root.resolve())).upgrade(str(legacy_path), remote_only, facet), upgrade=True)

    @staticmethod
    def _required(wire: Wire) -> Receipt:
        receipt = NativeEmbeddingResume._decode(wire)
        if receipt is None:
            raise NativeEmbeddingJournalError("unexpected no-work embedding receipt")
        return receipt

    @staticmethod
    def _decode(wire: Wire, *, upgrade: bool = False) -> Receipt | None:
        (stage, raw, error, native_code, system, sqlite, cleanup, extent, guard, marker,
         snapshot, reservation, seal, publication, configuration, declaration) = wire
        effects = (guard, marker, snapshot, reservation, seal, publication, configuration, declaration)
        if extent not in (0, 1, 2) or any(value not in (0, 1, 2) for value in effects):
            raise NativeEmbeddingJournalError("invalid native embedding migration extent")
        if upgrade and stage == 12 and not (raw or error or native_code or system or sqlite or cleanup or extent or any(effects)):
            return None
        if not raw:
            raise NativeEmbeddingJournalError(
                f"{error or 'Native embedding migration refused'} (stage={stage}, code={native_code}, "
                f"system={system}, sqlite={sqlite}, cleanup={cleanup}, extent={extent}, effects={effects})"
            )
        record = json.loads(raw)
        if not isinstance(record, dict) or (stage == 0 and
                (record.get("stage") != "completed" or error or native_code or system or sqlite or cleanup or extent == 2 or 2 in effects)):
            raise NativeEmbeddingJournalError("invalid native embedding migration receipt")
        return Receipt(stage, record, error, native_code, system, sqlite, cleanup, extent, guard, marker,
                       snapshot, reservation, seal, publication, configuration, declaration)
