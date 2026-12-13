from __future__ import annotations

from dataclasses import dataclass
from contextlib import ExitStack
from pathlib import Path

from pal.core.runtime_config import RuntimeConfig
from pal.memory.embedding import build_ollama_embedding_provider_from_config
from pal.memory.service import MemoryService
from pal.memory.storage import MemoryStorage
from pal.memory.native_fence import NativeMemoryFenceRecovery
from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
from pal.memory.native_generation import NativeMemoryGeneration
from pal.plugins.contracts import PluginBuildContext
from pal.plugins.l3 import SQLiteVecL3Plugin, register_with_core as register_l3_with_core


@dataclass
class SQLiteVecL3BuiltinBundle:
    runtime_root: Path | None = None
    plugin_id: str = "sqlite_vec_l3"
    version: str = "0.1.1"
    fence_recovery: NativeMemoryFenceRecovery | None = None
    catalogue_initializer: NativeMemoryCatalogueInitialization | None = None
    generation_owner: NativeMemoryGeneration | None = None

    def start(self, scope):
        with ExitStack() as cleanup:
            return self._start(scope, cleanup)

    def _start(self, scope, cleanup):
        memory_service: MemoryService = scope.core_context.require_port("memory:memory")
        config = RuntimeConfig.load(self.runtime_root) if self.runtime_root is not None else RuntimeConfig.defaults()
        repository_args = {}
        if self.runtime_root is not None:
            storage = MemoryStorage(self.runtime_root, catalogue_initializer=self.catalogue_initializer, generation_owner=self.generation_owner)
            legacy = self.runtime_root / "pal.sqlite3"
            storage.migrate(legacy) if legacy.exists() else storage.create_initial()
            if self.fence_recovery is not None:
                self.fence_recovery.recover(self.runtime_root)
            else:
                storage.recover_abandoned_fence()
            repository_args["repository"] = storage.open()
            cleanup.callback(repository_args["repository"].close)
        plugin = SQLiteVecL3Plugin(
            service=memory_service,
            embedding_provider=build_ollama_embedding_provider_from_config(config),
            **repository_args,
        )
        if repository_args:
            scope.defer(plugin.close)
        cleanup.pop_all()
        return register_l3_with_core(scope.context, plugin)


def build_plugin(context: PluginBuildContext) -> SQLiteVecL3BuiltinBundle:
    recovery = context.services.get("memory_fence_recovery")
    if recovery is not None and not isinstance(recovery, NativeMemoryFenceRecovery):
        raise TypeError("invalid memory fence recovery service")
    catalogue = context.services.get("memory_catalogue_initializer")
    if catalogue is not None and not isinstance(catalogue, NativeMemoryCatalogueInitialization):
        raise TypeError("invalid memory catalogue initialization service")
    generation = context.services.get("memory_generation_owner")
    if generation is not None and not isinstance(generation, NativeMemoryGeneration):
        raise TypeError("invalid memory generation owner service")
    return SQLiteVecL3BuiltinBundle(runtime_root=context.runtime_root, fence_recovery=recovery,
                                   catalogue_initializer=catalogue, generation_owner=generation)
