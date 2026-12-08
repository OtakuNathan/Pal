"""Typed adapter for the native memory-candidate normalization boundary."""
from __future__ import annotations

import json
from typing import Any, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory

from pal.memory.proposals import MAX_MEMORY_CANDIDATES


class _Normalizer(Protocol):
    def normalize(self, raw: str, capped: bool, limit: int) -> tuple[int, str, str]: ...


class _Module(Protocol):
    MEMORY_CANDIDATE_NORMALIZER_ENABLED: int
    def MemoryCandidateNormalizer(self, version: int) -> _Normalizer: ...


def encode_json_value(value: object) -> str:
    # The cross-language edge supplies JSON values. Do not let json.dumps
    # silently convert tuples into arrays or non-string keys into strings.
    pending = [value]
    seen: set[int] = set()
    while pending:
        item = pending.pop()
        kind = type(item)
        if kind in (str, int, float, bool, type(None)):
            continue
        if kind not in (list, dict):
            raise ValueError("native memory candidate input must be a JSON value")
        if id(item) in seen:
            continue
        seen.add(id(item))
        if isinstance(item, dict):
            if any(type(key) is not str for key in item):
                raise ValueError("native memory candidate input must be a JSON value")
            pending.extend(item.values())
        elif isinstance(item, list):
            pending.extend(item)
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False)


class NativeMemoryCandidateNormalizer:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(lambda: ((native.MEMORY_CANDIDATE_NORMALIZER_ENABLED,), native.MemoryCandidateNormalizer),
                                      (1,), "native memory candidate normalizer unavailable")
        self._owner = factory(1)

    def __call__(self, value: object, *, limit: int | None = MAX_MEMORY_CANDIDATES) -> tuple[list[dict[str, Any]], list[str]]:
        raw = encode_json_value(value)
        bound = 0 if limit is None else max(0, min(limit, 2**32 - 1))
        code, candidates, diagnostics = self._owner.normalize(raw, limit is not None, bound)
        if code == 1:
            raise ValueError("native memory candidate input is invalid JSON")
        if code != 0:
            raise RuntimeError(f"native memory candidate normalization refused (code={code})")
        return cast(list[dict[str, Any]], json.loads(candidates)), cast(list[str], json.loads(diagnostics))
