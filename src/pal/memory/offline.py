"""Select one offline Memory owner while the caller holds the runtime lease."""
from __future__ import annotations

from pathlib import Path
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from pal.memory.storage import MemoryStorage


def select_offline_storage(root: Path, *, read_only: bool = False) -> MemoryStorage:
    from pal.core.native_backend import select_native_module
    from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
    from pal.memory.native_generation import NativeMemoryGeneration
    from pal.memory.storage import MemoryStorage

    module = select_native_module(None)
    if module is None:
        return MemoryStorage(root, read_only=read_only)
    # An installed but incompatible Native ABI refuses; the legacy owner
    # is chosen only for a genuinely portable installation.
    return MemoryStorage(root, read_only=read_only,
                         catalogue_initializer=NativeMemoryCatalogueInitialization(module),
                         generation_owner=NativeMemoryGeneration(module))
