"""Helpers for result-side guidance: failure instructions, action identity,
and single-result dedup (task package v2 §6-§8).

These functions neither execute tools, capture snapshots, nor consult any
display history. Malformed candidates produce local diagnostics. Selection
depends only on the captured call context and the current result's facts.
"""
from __future__ import annotations

import json
import logging
from dataclasses import dataclass
from typing import Any, Iterable, Mapping, Sequence

from pal.shared.tool_protocol import ToolAffordance
from pal.shared.tool_outcomes import EffectOutcome, RetryDirective

# §8.4: a small internal constant cap; no new user configuration matrix.
MAX_RESULT_AFFORDANCES = 3

_CALL_TOOL = "call_tool"
_LOGGER = logging.getLogger(__name__)


@dataclass(frozen=True, order=True)
class ActionKey:
    """Semantic identity of one suggested action (§8.2)."""

    alias: str
    arguments_json: str


def _canonical_json(value: Any) -> str:
    """Sort object keys, preserve array order and value-type distinctions."""

    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def _unwrap_call_tool(arguments: Mapping[str, Any]) -> tuple[str, Mapping[str, Any]] | None:
    """Unwrap only the known call_tool envelope; never rewrite other shapes."""

    if not isinstance(arguments, Mapping):
        return None
    name = arguments.get("name")
    inner = arguments.get("args", {})
    if not isinstance(name, str) or not name.strip():
        return None
    if not isinstance(inner, Mapping):
        return None
    if set(arguments.keys()) - {"name", "args"}:
        return None
    return name, inner


def action_key(affordance: ToolAffordance) -> ActionKey:
    """Direct ``foo(args)`` and ``call_tool(name='foo', args=args)`` share a key.

    ``man_tool(name='foo')`` remains a different action from executing foo.
    """

    if str(affordance.tool or "") == _CALL_TOOL:
        unwrapped = _unwrap_call_tool(affordance.arguments)
        if unwrapped is not None:
            alias, arguments = unwrapped
            return ActionKey(alias=str(alias), arguments_json=_canonical_json(arguments))
    return ActionKey(
        alias=str(affordance.tool or ""),
        arguments_json=_canonical_json(affordance.arguments),
    )


def normalize_affordances(
    candidates: Iterable[ToolAffordance],
    *,
    limit: int | None = MAX_RESULT_AFFORDANCES,
) -> list[ToolAffordance]:
    """Dedup by action key within one logical result, keeping producer order.

    Choice precedes dedup (§8.1): producers must not emit unwanted candidates
    in the first place; this pass only merges genuine repeats. Idempotent.
    """

    merged: dict[ActionKey, ToolAffordance] = {}
    for candidate in candidates:
        try:
            candidate = ToolAffordance.model_validate(candidate)
            if not candidate.reason.strip():
                continue
            key = action_key(candidate)
        except Exception:
            _LOGGER.warning("Dropping malformed tool result affordance", exc_info=True)
            continue
        if key not in merged:
            merged[key] = candidate
    values = list(merged.values())
    return values if limit is None else values[: max(0, limit)]


def filter_resolvable_affordances(
    candidates: Sequence[ToolAffordance],
    *,
    resolvable_aliases: Iterable[str],
) -> list[ToolAffordance]:
    """Drop candidates whose action alias is not usable in the captured view.

    Validation happens against the generation and role scope captured for the
    logical call (§8.3); suggestions never widen capabilities. Unusable
    candidates are dropped, not rewritten into discovery actions.
    """

    known = set(resolvable_aliases)
    return [item for item in candidates if action_key(item).alias in known]


def resolve_failure_guidance(
    *,
    handler_recovery_hint: str,
    handler_affordances: Sequence[ToolAffordance],
) -> tuple[str, list[ToolAffordance]]:
    """Keep only occurrence-specific guidance until the captured scope is known."""
    hint = str(handler_recovery_hint or "").strip()
    # Apply the count limit only after route/schema/scope filtering.
    actions = normalize_affordances(handler_affordances, limit=None)
    return hint, actions


def missing_recovery(effect: EffectOutcome, retry: RetryDirective) -> str:
    """Conservative handling for a provider contract violation, never a replay grant."""
    if effect is EffectOutcome.APPLIED:
        return "Do not repeat the change. Inspect the affected state to recover the result."
    if retry is RetryDirective.DO_NOT_RETRY:
        return "Stop here and report the blocker. Do not retry this operation."
    if effect is EffectOutcome.UNKNOWN or retry is RetryDirective.RECONCILE_FIRST:
        return "Check the operation's actual state before retrying. If it cannot be verified, stop and ask the user."
    if retry is RetryDirective.CORRECT_INPUT:
        return "Check the tool contract and correct the reported input before retrying."
    return "Check the reported condition first. Retry only once it has cleared."


__all__ = [
    "missing_recovery",
    "MAX_RESULT_AFFORDANCES",
    "ActionKey",
    "action_key",
    "filter_resolvable_affordances",
    "normalize_affordances",
    "resolve_failure_guidance",
]
