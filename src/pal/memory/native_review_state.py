"""Native review state reducer facade; channel facts stay at the language edge."""
from __future__ import annotations

import json
import re
from dataclasses import asdict
from typing import Any, Protocol, cast

from pal.control.contracts import (ControlDelivery, ControlDeliveryKind, ControlRoute, InteractionButtonSpec,
                                   InteractionInputSpec, InteractionItemSpec, InteractionMessageSpec)
from pal.control.interactions import delivery_for_interaction, delivery_for_reply
from pal.memory.contracts import L3CommitRequest
from pal.memory.native_proposals import encode_json_value
from pal.memory.proposals import MemoryCandidateNormalizer
from pal.memory.review_presentation import panel_notice
from pal.memory.review_state import ReviewAction, ReviewRequestBatch, ReviewState


Receipt = tuple[int, str, str, bool]
Identity = tuple[bool, str, str, str, str, bool]
Action = tuple[str, str, str, str, str | None]
PendingQuery = tuple[Identity, tuple[tuple[bool, Identity], ...]]
PanelFacts = tuple[str, str, str, str, str, str, bool, bool]


class _Owner(Protocol):
    def create(self, batch: str, provider: str, source: str, route: str, candidates: str, legacy: bool) -> Receipt: ...
    def check_owner(self, value: tuple[Identity, Identity]) -> Receipt: ...
    def select_pending(self, value: PendingQuery) -> Receipt: ...
    def requests(self, state: str, source_task: str) -> tuple[int, str, str, str, bool, tuple[str, ...]]: ...
    def resume(self, state: str, route: str) -> Receipt: ...
    def apply(self, state: str, value: Action) -> Receipt: ...
    def submit(self, state: str, value: Action, requests: int, digest: str) -> Receipt: ...
    def check_submission(self, state: str, digest: str) -> Receipt: ...
    def should_reconcile(self, state: str) -> Receipt: ...
    def matches_provider(self, state: str, provider: str, available: bool) -> Receipt: ...
    def reconcile(self, state: str, digest: str, receipt_digest: str, refs_json: str) -> Receipt: ...
    def project_panel(self, state: str, facts: PanelFacts) -> Receipt: ...
    def finish(self, state: str, refs: str, result: str) -> Receipt: ...
    def fail(self, state: str, error: str, result: str) -> Receipt: ...


class _Module(Protocol):
    MEMORY_REVIEW_STATE_ENABLED: int
    def MemoryReviewState(self, version: int) -> _Owner: ...


def _json(value: object) -> str:
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False)


def _identity(route: dict[str, Any] | None) -> Identity:
    # These are channel-neutral normalized identity facts, not a permission
    # decision. Native compares exactly the same legacy route strings.
    if route is None:
        return False, "", "", "", "", False
    target = route.get("reply_target") or {}
    return (True, route["endpoint_id"], str(target.get("chat_id") or ""),
            str(target.get("thread_id") or ""), str(target.get("user_id") or ""),
            bool(target.get("user_id")))


def _action(args: dict[str, Any]) -> Action:
    decision, candidate = args.get("decision"), args.get("candidate_id")
    values = args.get("input_values")
    value = values.get("value") if isinstance(values, dict) else None
    return (str(args.get("revision")), decision if isinstance(decision, str) else "",
            candidate if isinstance(candidate, str) else "", str(args.get("field") or ""),
            value if isinstance(value, str) else None)


def _check(receipt: Receipt) -> None:
    code, diagnostic, _, _ = receipt
    if code == 1:
        raise ValueError(diagnostic)
    if code:
        raise RuntimeError(diagnostic or f"native memory review state refused (code={code})")


def _state(receipt: Receipt) -> ReviewState:
    _check(receipt)
    _, _, raw, submit = receipt
    if not raw or submit:
        raise RuntimeError("native memory review state receipt mismatch")
    return cast(ReviewState, json.loads(raw))


def _boolean(receipt: Receipt) -> bool:
    _check(receipt)
    _, _, raw, submit = receipt
    if submit or raw not in {"true", "false"}:
        raise RuntimeError("native memory review boolean receipt mismatch")
    return raw == "true"


class NativeReviewStatePolicy:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        try:
            enabled, factory = native.MEMORY_REVIEW_STATE_ENABLED, native.MemoryReviewState
        except AttributeError as error:
            raise RuntimeError("native memory review state contract unavailable") from error
        if enabled != 5 or not callable(factory):
            raise RuntimeError("native memory review state contract unavailable")
        self._owner = factory(5)

    def create(self, batch_id: str, provider_id: str, source: dict[str, Any], route: ControlRoute,
               candidates: list[dict[str, Any]], normalizer: MemoryCandidateNormalizer, *, legacy: bool) -> ReviewState:
        # The native stage directly reuses the compiled candidate normalizer;
        # the portable normalizer argument is only used by the legacy policy.
        return _state(self._owner.create(batch_id, provider_id, _json(source), _json(asdict(route)),
                                         encode_json_value(candidates), legacy))

    def check_owner(self, state: ReviewState, route: ControlRoute | None) -> None:
        receipt = self._owner.check_owner((_identity(state["route"]), _identity(asdict(route) if route else None)))
        _check(receipt)
        if receipt[2] or receipt[3]:
            raise RuntimeError("native memory review ownership receipt mismatch")

    def select_pending(self, states: list[ReviewState], route: ControlRoute | None) -> ReviewState:
        # The order is the durable storage owner's list order. Only normalized
        # route facts cross here, not a duplicate copy of each full draft.
        receipt = self._owner.select_pending((
            _identity(asdict(route) if route else None),
            tuple((state["status"] == "completed", _identity(state.get("route"))) for state in states),
        ))
        _check(receipt)
        _, _, raw, submit = receipt
        if submit or not raw.isdecimal() or int(raw) >= len(states):
            raise RuntimeError("native memory review pending selection receipt mismatch")
        return states[int(raw)]

    def request_batch(self, state: ReviewState) -> ReviewRequestBatch:
        code, diagnostic, raw, digest, requires_validation, refs = self._owner.requests(_json(state), str(state["source"].get("task_id") or ""))
        _check((code, diagnostic, "", False))
        if (not raw or not re.fullmatch(r"[0-9a-f]{64}", digest)
                or not isinstance(requires_validation, bool) or not isinstance(refs, tuple)
                or not all(isinstance(ref, str) for ref in refs)):
            raise RuntimeError("native memory review request receipt mismatch")
        return ReviewRequestBatch(tuple(L3CommitRequest(**row) for row in json.loads(raw)), digest,
                                  requires_validation, refs)

    def requests(self, state: ReviewState) -> tuple[L3CommitRequest, ...]:
        return self.request_batch(state).requests

    def resume(self, state: ReviewState, route: ControlRoute) -> ReviewState:
        return _state(self._owner.resume(_json(state), _json(asdict(route))))

    def apply(self, state: ReviewState, args: dict[str, Any]) -> ReviewAction:
        receipt = self._owner.apply(_json(state), _action(args))
        _check(receipt)
        if not receipt[2]:
            raise RuntimeError("native memory review action receipt mismatch")
        return ReviewAction(cast(ReviewState, json.loads(receipt[2])), receipt[3])

    def submit(self, state: ReviewState, args: dict[str, Any], requests: int, digest: str) -> ReviewState:
        return _state(self._owner.submit(_json(state), _action(args), requests, digest))

    def check_submission(self, state: ReviewState, digest: str) -> None:
        receipt = self._owner.check_submission(_json(state), digest)
        _check(receipt)
        if receipt[2] or receipt[3]:
            raise RuntimeError("native memory review submission receipt mismatch")

    def should_reconcile(self, state: ReviewState) -> bool:
        return _boolean(self._owner.should_reconcile(_json(state)))

    def matches_provider(self, state: ReviewState, provider_id: str | None) -> bool:
        return _boolean(self._owner.matches_provider(_json(state), provider_id or "", provider_id is not None))

    def reconcile(self, state: ReviewState, digest: str, receipt_digest: str, refs_json: str) -> ReviewState:
        return _state(self._owner.reconcile(_json(state), digest, receipt_digest, refs_json))

    def delivery(self, state: ReviewState, route: ControlRoute | None, *, view: str = "overview",
                 candidate_id: str = "", field: str = "", banner: str = "", opening: bool = False) -> ControlDelivery:
        # Keep the platform's public diagnostic redaction at its existing
        # external failure boundary; the native projector receives safe text.
        append_notice, notice = (False, "") if state["status"] == "completed" else panel_notice(state, banner)
        source = state["source"]
        panel = _state(self._owner.project_panel(_json(state), (
            view, candidate_id, field, str(source.get("source_label") or ""), str(source.get("task_id") or ""),
            notice, append_notice, opening)))
        mode, batch_id, revision = panel["mode"], panel["batch_id"], panel["revision"]
        if mode == "reply":
            return delivery_for_reply(route, panel["text"])
        if mode not in {"interactive_open", "interactive_update", "interactive_resolve"}:
            raise RuntimeError("native memory review delivery receipt mismatch")

        def button(value: dict[str, Any]) -> InteractionButtonSpec:
            return InteractionButtonSpec(value["label"], "control.action.dispatch", {
                "action_kind": "memory_candidate_decision", "target_scope": "memory", "target_id": batch_id,
                "args": {"decision": value["decision"], "revision": revision, "candidate_id": value["candidate"],
                         "field": value["field"]}})

        def rows(values: list[list[dict[str, Any]]]) -> tuple[tuple[InteractionButtonSpec, ...], ...]:
            return tuple(tuple(button(item) for item in row) for row in values)

        spec = InteractionMessageSpec(batch_id, "memory_candidate_approval", route, panel["text"],
            rows(panel["buttons"]), revision=revision,
            items=tuple(InteractionItemSpec(item["item_id"], item["title"], item["text"], item["state"],
                                            rows(item["buttons"])) for item in panel["items"]),
            inputs=tuple(InteractionInputSpec(item["input_id"], item["label"], item["value"], button(item["submit"]))
                         for item in panel["inputs"]))
        return delivery_for_interaction(route, cast(ControlDeliveryKind, mode), spec)

    def finish(self, state: ReviewState, refs: list[str], provider_result: dict[str, Any] | None = None) -> ReviewState:
        return _state(self._owner.finish(_json(state), _json(refs), _json(provider_result)))

    def fail(self, state: ReviewState, error: str, provider_result: dict[str, Any]) -> ReviewState:
        return _state(self._owner.fail(_json(state), error, _json(provider_result)))
