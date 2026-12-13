"""Language facade for native Recall, with one exact physical provider effect."""
from __future__ import annotations

import json
from collections.abc import Callable
from typing import Any, Protocol, cast

from pal.foundation.diagnostics import exception_reason
from pal.foundation.native_contracts import bind_native_factory
from pal.memory.contracts import L3ProviderResolver, L3RecallView, MemoryQuery
from pal.memory.native_proposals import encode_json_value
from pal.shared import IntrospectionResult, RuntimeStatus

_Input = tuple[str, str, str, str, str, str, tuple[str, ...], tuple[str, ...], str | None, int]
_Query = tuple[str, str, str, str, str, str, tuple[str, ...], tuple[str, ...], str | None, int]
_FacetReply = tuple[bool, str, str, str, str]


class _Owner(Protocol):
    def recall(self, args: _Input, facet: Callable[[_Query], _FacetReply]) -> tuple[int, str, str, str]: ...


class _Module(Protocol):
    MEMORY_RECALL_ENABLED: int
    def MemoryRecall(self, version: int) -> _Owner: ...


class NativeRecallPolicy:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(lambda: ((native.MEMORY_RECALL_ENABLED,), native.MemoryRecall),
                                      (1,), "native memory recall unavailable")
        self._owner = factory(1)

    def recall(self, args: dict[str, Any], active_provider: str, resolve: L3ProviderResolver) -> IntrospectionResult:
        # The tool facade already validates declared arguments. Transfer
        # values without deciding provider, scope, defaults or projection.
        values: _Input = (
            active_provider, str(args.get("provider_id") or ""), str(args.get("mem_ref") or ""),
            str(args.get("level") or ""), str(args.get("task_id") or ""), str(args.get("view") or ""),
            tuple(str(value) for value in args.get("queries") or []),
            tuple(str(value) for value in args.get("topic_scope") or []),
            str(args["kind"]) if args.get("kind") is not None else None,
            int(args.get("limit") or 0),
        )

        def facet(value: _Query) -> _FacetReply:
            provider, ref, level, task, view, scope, queries, topics, kind, limit = value
            try:
                selected = resolve(provider)
                if selected.provider_id != provider:
                    return False, selected.provider_id, "", "", "memory recall provider binding mismatch"
                result = selected.recall(MemoryQuery(
                    mem_ref=ref or None, level=level, task_id=task or None,
                    view=L3RecallView(view), scope=scope or None,
                    queries=list(queries), topic_scope=list(topics), kind=kind, limit=limit,
                ))
                return True, selected.provider_id, encode_json_value(result.hits or []), encode_json_value(result.metadata or {}), ""
            except Exception as error:
                return False, provider, "", "", exception_reason(error)

        code, structured, text, diagnostic = self._owner.recall(values, facet)
        if code != 0:
            raise RuntimeError(diagnostic or f"native memory recall refused (code={code})")
        return IntrospectionResult(status=RuntimeStatus.OK, text="memory recall result",
                                   structured=cast(dict[str, Any], json.loads(structured)), llm_text=text)
