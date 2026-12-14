from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import TYPE_CHECKING, Callable, cast

from pal.artifact.capabilities import register_with_core
from pal.artifact.repository import ArtifactRepository
from pal.artifact.service import ArtifactManager
from pal.plugins.contracts import PluginBuildContext

if TYPE_CHECKING:
    from pal.core.module_registry import ModuleHandle
    from pal.plugins.lifecycle import PluginScope


@dataclass
class ArtifactPlugin:
    runtime_root: Path
    plugin_id: str = "artifact"
    version: str = "1.0.0"
    repository: ArtifactRepository | None = None

    def start(self, scope: PluginScope) -> ModuleHandle:
        repository = self.repository if self.repository is not None else ArtifactRepository()
        service = ArtifactManager(runtime_root=self.runtime_root, repository=repository)
        service.recover_lifecycle()
        return register_with_core(scope.context, service)


def build_plugin(context: PluginBuildContext) -> ArtifactPlugin:
    factory = context.services.get("artifact_repository_factory")
    if factory is None:
        return ArtifactPlugin(context.runtime_root)
    # The resident owns this callable across plugin import generations.
    # Do not compare a reloaded plugin-local class identity.
    if not callable(factory):
        raise TypeError("invalid native artifact repository factory")
    database_path = context.services.get("runtime_db_path")
    if not isinstance(database_path, (str, Path)):
        raise TypeError("native artifact repository requires configured database path")
    return ArtifactPlugin(context.runtime_root, repository=cast(Callable[[Path], ArtifactRepository], factory)(Path(database_path)))
