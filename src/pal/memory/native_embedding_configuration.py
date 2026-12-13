"""Native compare-and-commit receipt for the offline embedding configuration."""
from __future__ import annotations

import json
from pathlib import Path
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory


class _Module(Protocol):
    MEMORY_EMBEDDING_CONFIGURATION_ENABLED: int

    def embedding_configuration(self, root: str, patch: str, before: str, target: str) -> tuple[int, int, int, int, str]: ...


class NativeEmbeddingConfiguration:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._call = bind_native_factory(
            lambda: ((declared.MEMORY_EMBEDDING_CONFIGURATION_ENABLED,), declared.embedding_configuration),
            (1,), "native embedding configuration contract unavailable",
        )

    def prepare(self, root: Path, patch: dict[str, str | list[str]], before: str) -> str:
        return self._apply(root, patch, before, "")

    def settle(self, root: Path, patch: dict[str, str | list[str]], before: str, target: str) -> str:
        if len(target) != 64 or any(ch not in "0123456789abcdef" for ch in target):
            raise ValueError("invalid planned embedding configuration digest")
        return self._apply(root, patch, before, target)

    def _apply(self, root: Path, patch: dict[str, str | list[str]], before: str, target: str) -> str:
        stage, system, cleanup, extent, digest = self._call(
            str(root.resolve()), json.dumps(patch, ensure_ascii=False), before, target,
        )
        if (stage or system or cleanup or extent != (1 if target else 0) or len(digest) != 64
                or any(ch not in "0123456789abcdef" for ch in digest) or (target and digest != target)):
            raise RuntimeError(
                f"native embedding configuration refused (stage={stage}, system={system}, "
                f"cleanup={cleanup}, extent={extent})"
            )
        return digest
