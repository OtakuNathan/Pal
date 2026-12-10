"""Build a role's private Memory owners and read-only pinned L3 facade."""
from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path
from typing import cast

from pal.memory import MemoryService
from pal.foundation.native_contracts import require_native_version
from pal.memory.history_owner import native_history_owner_factory
from pal.memory.metadata_state import NativeMemoryMetadataState
from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata
from pal.memory.native_proposals import NativeMemoryCandidateNormalizer
from pal.memory.native_providers import NativeL3PluginRegistry
from pal.memory.native_recall import NativeRecallPolicy
from pal.memory.role_recall_ledger import NativeRoleRecallLedger
from pal.memory.native_turn_storage import NativeTableModule, native_turn_table_factory
from pal.memory.service import InMemoryL1Store
from pal.memory.turn_ir import L1TurnStore
from pal.memory.embedding_config import embedding_from_configuration
from pal.memory.storage import MemoryStorage
from pal.memory.native_generation_retention import NativeRoleMemoryBinding, RoleBindingReceipt
from pal.plugins.l3 import SQLiteVecL3Plugin


@dataclass(frozen=True, slots=True)
class NativeRoleMemoryOwners:
    service: MemoryService
    checkpoint_metadata: NativeMemoryCheckpointMetadata
    binding: NativeRoleMemoryBinding | None

    @classmethod
    def bind(cls, module: object, *, pinned: bool) -> NativeRoleMemoryOwners:
        # Admission is cold and complete. A role has its own table, root
        # and metadata owner; the shared read-only L3 facade is separate.
        binding = NativeRoleMemoryBinding(module) if pinned else None
        declared = cast(NativeTableModule, module)
        require_native_version(lambda: declared.HISTORY_CONVERSATION_STAMPS_ENABLED, 1,
                               "native conversation stamp owner contract unavailable")
        table = native_turn_table_factory(module, require_passive_contract=True)
        root = native_history_owner_factory(module)
        metadata = NativeMemoryMetadataState(module)
        # A role's recalled-source ledger is a real domain fact. Do not
        # apply the resident's retired-projection contract to the worker.
        checkpoint = NativeMemoryCheckpointMetadata(module, retire_legacy_projection=False)
        recall = NativeRecallPolicy(module)
        candidates = NativeMemoryCandidateNormalizer(module)
        providers = NativeL3PluginRegistry(module)
        role_refs = NativeRoleRecallLedger(module) if pinned else None
        service = MemoryService(
            l1_store=InMemoryL1Store(L1TurnStore(table_factory=table)),
            l2_store=None,
            providers=providers,
            history_owner_factory=root,
            metadata_state=metadata,
            role_recall_refs=role_refs,
            recall_policy=recall,
            memory_candidate_normalizer=candidates,
        )
        _ = service.history_root  # Bind the actual initial owning root.
        return cls(service, checkpoint, binding)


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
