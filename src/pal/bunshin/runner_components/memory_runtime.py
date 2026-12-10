"""Build a role's read-only, generation-pinned L3 runtime."""
from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path

from pal.memory import MemoryService
from pal.memory.embedding_config import embedding_from_configuration
from pal.memory.storage import MemoryStorage
from pal.memory.native_generation_retention import NativeRoleMemoryBinding, RoleBindingReceipt
from pal.plugins.l3 import SQLiteVecL3Plugin


@dataclass
class RoleMemoryRuntime:
    provider: SQLiteVecL3Plugin

    def close(self) -> None:
        self.provider.close()


class _PinnedRoleMemoryStorage(MemoryStorage):
    """Read-only provider facade for one admitted immutable binding."""

    def __init__(self, runtime_root: Path, binding: RoleBindingReceipt) -> None:
        super().__init__(runtime_root, read_only=True)
        self._binding = binding

    def provider_for_generation(self, generation_id: str) -> str:
        if generation_id != self._binding.generation:
            raise RuntimeError("native role memory provider requested an unbound generation")
        return self._binding.provider


def build_role_memory(runtime_root: Path, *, service: MemoryService, workflow_id: str,
                      native_binding: NativeRoleMemoryBinding | None = None) -> RoleMemoryRuntime:
    binding = native_binding.observe(runtime_root, workflow_id) if native_binding is not None else None
    storage = _PinnedRoleMemoryStorage(runtime_root, binding) if binding is not None else MemoryStorage(runtime_root, read_only=True)
    generation = binding.generation if binding is not None else storage.pinned(workflow_id)
    repository = storage.open(generation, read_only=True)
    try:
        has_configuration = repository.database.execute_sql(
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name='memory_embedding_configuration'").fetchone()
        row = (repository.database.execute_sql(
            "SELECT configuration_json FROM memory_embedding_configuration WHERE singleton=1").fetchone()
            if has_configuration else None)
        # Retained pre-upgrade generations have no constructor metadata. Preserve
        # their exact/lexical/topic reads without guessing a vector transport or
        # writing provenance into the workflow's pinned database. Present but
        # invalid configuration still fails rather than hiding corruption.
        embedding = embedding_from_configuration(json.loads(row[0])) if row is not None else None
        if binding is not None:
            # Reobserve the same pin/provider after the existing repository's
            # read lease is acquired. No backend selection on a failed receipt.
            assert native_binding is not None
            if native_binding.observe(runtime_root, workflow_id) != binding:
                raise RuntimeError("native role memory binding changed during read lease admission")
            provider_id = binding.provider
        else:
            provider_id = storage.provider_for_generation(repository.generation_id)
        provider = SQLiteVecL3Plugin(service=service, repository=repository,
            provider_id=provider_id,
            embedding_provider=embedding, read_only=True, use_default_embedding=False)
        return RoleMemoryRuntime(provider)
    except BaseException:
        repository.close()
        raise
