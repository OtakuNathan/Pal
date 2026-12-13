"""Recall ownership contract; the portable implementation remains the legacy oracle."""
from __future__ import annotations

from typing import Any, Protocol

from pal.memory.contracts import L3ProviderResolver, MemoryQuery
from pal.memory.rendering import build_recall_structured_payload, normalize_recall_view, render_recall_result_for_llm
from pal.shared import IntrospectionResult, RuntimeStatus


class RecallPolicy(Protocol):
    def recall(self, args: dict[str, Any], active_provider: str, resolve: L3ProviderResolver) -> IntrospectionResult: ...


class PortableRecallPolicy:
    def recall(self, args: dict[str, Any], active_provider: str, resolve: L3ProviderResolver) -> IntrospectionResult:
        provider_id = str(args.get("provider_id") or active_provider).strip()
        provider = resolve(provider_id)
        task_id = str(args.get("task_id") or "").strip() or None
        query = MemoryQuery(
            mem_ref=str(args.get("mem_ref") or "").strip() or None,
            level=str(args.get("level") or "warm"),
            queries=[str(value) for value in list(args.get("queries") or [])],
            topic_scope=[str(value) for value in list(args.get("topic_scope") or [])],
            task_id=task_id,
            limit=int(args.get("limit") or 5),
            kind=str(args.get("kind")) if args.get("kind") is not None else None,
            scope="task" if task_id else None,
            view=normalize_recall_view(args.get("view")),
        )
        result = provider.recall(query)
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="memory recall result",
            structured=build_recall_structured_payload(provider_id=provider_id, query=query, result=result, view=query.view),
            llm_text=render_recall_result_for_llm(provider_id=provider_id, query=query, result=result, view=query.view),
        )
