"""The generation capability provided by SQLite-backed L3 implementations."""
from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import TYPE_CHECKING, Protocol

if TYPE_CHECKING:
    from pal.memory.repository import MemoryDurableRepository
    from pal.memory.storage import MemoryStorage


@dataclass(frozen=True, slots=True)
class GenerationRegistrationFacts:
    catalog_path: Path
    selected_provider: str


@dataclass(frozen=True, slots=True)
class BackendBindingFacts:
    repository_generation: str
    ready: bool


@dataclass(frozen=True, slots=True)
class GenerationBindingFacts:
    catalog_path: Path
    catalog_generation: str
    catalog_provider: str
    backend: BackendBindingFacts


class GenerationBindingPort(Protocol):
    """Observe and bind generations without exposing a repository or catalog."""

    def catalog_identity(self) -> Path: ...
    def registration_facts(self) -> GenerationRegistrationFacts: ...
    def binding_facts(self, generation_id: str) -> GenerationBindingFacts: ...
    def backend_binding_facts(self, generation_id: str) -> BackendBindingFacts: ...
    def bind_generation(self, generation_id: str) -> None: ...


class SqliteGenerationPort(GenerationBindingPort, Protocol):
    """Additional SQLite-specific operations used by storage migration."""
    @property
    def storage(self) -> MemoryStorage: ...
    @property
    def repository(self) -> MemoryDurableRepository: ...
    @property
    def profile(self) -> dict[str, str | None]: ...
    @property
    def migration_identity(self) -> dict[str, str | None]: ...
    def prepare_generation(self, repository: MemoryDurableRepository, documents: Sequence[str] | None = None) -> None: ...
    def generation_is_bound(self, generation_id: str) -> bool: ...
    def retire_generation(self, generation_id: str) -> None: ...
    def index_generation(self, generation_id: str, *, limit: int) -> dict[str, object]: ...
    def finish_indexing(self, generation_id: str) -> None: ...
