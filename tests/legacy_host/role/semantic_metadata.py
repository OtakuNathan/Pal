"""Role semantic RPC metadata projection; local resident IR is not admitted here."""
from __future__ import annotations

from collections.abc import Mapping
from typing import Any, Protocol, cast

from tests.legacy_host.role.llm_proxy import LLMProxyError
from pal.foundation.native_contracts import bind_native_factory

# Legacy interprocess semantic RPC vocabulary. Native in-process generation
# does not use this owner-field list for admission or serialization.
_LEGACY_REQUEST_FIELDS = frozenset({
    "_pal_replay_compatible_bindings", "artifact_scope_key", "artifact_turn_id",
    "cache_policy_selection", "cache_policy_snapshot", "context_candidates",
    "continuity_id", "developer_sections", "failure_context", "fragment_sections",
    "history_states", "history_visibility", "llm_capabilities", "llm_round_index",
    "prompt_cache_scope_id", "prompt_ir", "prompt_log_enabled", "reminder_sections",
    "runtime_reminder_text", "system_sections", "task_id", "think_levels",
    "turn_id", "user_context_blocks", "timeout_seconds", "stream_wall_timeout_seconds",
    "preferred_endpoint_id", "preferred_model_id", "purpose", "compaction_policy", "compact_includes_right_tail",
    "compaction_strategy", "compaction_op_id", "retained_result_call_ids", "typed_l1_projection",
    "compaction_attempt", "compaction_clock_kind", "compaction_clock_value", "response_mode_hint",
    "model_hooks_already_applied", "single_compaction_attempt", "preferred_endpoint_source",
    "endpoint_fallback_policy", "projection_scope_id", "transient_history",
    "max_output_recovery_enabled", "max_output_recovery_stage", "max_output_recovery_attempt",
    "retry_cause", "keepalive_compact_epoch",
})


_BIND_DROP = frozenset({
    "cache_policy_selection", "cache_policy_snapshot", "prompt_cache_scope_id", "projection_scope_id",
    "keepalive_compact_epoch", "_pal_replay_compatible_bindings", "preferred_endpoint_id",
    "preferred_model_id", "preferred_endpoint_source", "model_hooks_already_applied",
})
_PREPARE_DROP = frozenset({
    "bunshin_run_id", "max_output_tokens_source", "prompt_observation_tag",
    "_pal_replay_compatible_bindings", "cache_policy_selection", "cache_policy_snapshot", "keepalive_compact_epoch",
})
_ROLE_LOCAL_REQUEST = frozenset({"bunshin_run_id", "max_output_tokens_source", "prompt_observation_tag"})
_ROLE_LOCAL_MESSAGE = frozenset({"_pal_input_id", "recovery_of", "retry_note"})

Metadata = Mapping[str, Any]
Projected = tuple[dict[str, Any], tuple[dict[str, Any], ...]]
Receipt = tuple[int, tuple[int, ...], tuple[tuple[int, ...], ...], tuple[tuple[str, str], ...]]


class SemanticMetadataPolicy(Protocol):
    def bind(self, metadata: Metadata) -> dict[str, Any]: ...
    def prepare(self, metadata: Metadata, message_metadata: tuple[Metadata, ...], *,
                scope: str, endpoint: str) -> Projected: ...


class PortableSemanticMetadataPolicy:
    """Independent legacy oracle, never an implicit selected-owner fallback."""

    def bind(self, metadata: Metadata) -> dict[str, Any]:
        return {key: value for key, value in metadata.items() if key not in _BIND_DROP}

    def prepare(self, metadata: Metadata, message_metadata: tuple[Metadata, ...], *,
                scope: str, endpoint: str) -> Projected:
        if not scope.startswith("bunshin:"):
            raise LLMProxyError("unbound semantic broker scope")
        if set(metadata) - _LEGACY_REQUEST_FIELDS - _ROLE_LOCAL_REQUEST:
            raise LLMProxyError("unsupported semantic broker request metadata")
        result = {key: value for key, value in metadata.items() if key not in _PREPARE_DROP}
        result.update(turn_id=scope, artifact_turn_id=scope, preferred_endpoint_id=endpoint,
                      endpoint_fallback_policy="none")
        return result, tuple({key: value for key, value in message.items() if key not in _ROLE_LOCAL_MESSAGE}
                             for message in message_metadata)


PORTABLE_METADATA_POLICY = PortableSemanticMetadataPolicy()


class _Module(Protocol):
    ROLE_SEMANTIC_METADATA_ENABLED: int
    def compile_role_metadata_bind(self, keys: tuple[str, ...]) -> Receipt: ...
    def compile_role_metadata_prepare(self, value: tuple[str, str, tuple[str, ...], tuple[tuple[str, ...], ...]]) -> Receipt: ...


def _invalid() -> LLMProxyError:
    return LLMProxyError("native semantic metadata contract refused", kind="local_state")


def _accept(receipt: Receipt) -> None:
    code, request, messages, overrides = receipt
    if code == 0:
        return
    if request or messages or overrides:
        raise _invalid()
    if code == 2:
        raise LLMProxyError("unbound semantic broker scope")
    if code == 3:
        raise LLMProxyError("unsupported semantic broker request metadata")
    raise _invalid()


def _take(items: tuple[tuple[str, Any], ...], indices: tuple[int, ...]) -> dict[str, Any]:
    previous = -1
    result: dict[str, Any] = {}
    for index in indices:
        if type(index) is not int or not previous < index < len(items):
            raise _invalid()
        previous = index
        key, value = items[index]
        result[key] = value
    return result


class NativeSemanticMetadataPolicy:
    """Native field selection, Python ABI materialization of opaque values only."""

    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        self._bind = bind_native_factory(lambda: ((native.ROLE_SEMANTIC_METADATA_ENABLED,), native.compile_role_metadata_bind),
                                        (1,), "native semantic metadata bind unavailable")
        self._prepare = bind_native_factory(lambda: ((native.ROLE_SEMANTIC_METADATA_ENABLED,), native.compile_role_metadata_prepare),
                                           (1,), "native semantic metadata prepare unavailable")

    def bind(self, metadata: Metadata) -> dict[str, Any]:
        items = tuple(metadata.items())
        receipt = self._bind(tuple(key for key, _ in items))
        _accept(receipt)
        _, indices, messages, overrides = receipt
        if messages or overrides:
            raise _invalid()
        return _take(items, indices)

    def prepare(self, metadata: Metadata, message_metadata: tuple[Metadata, ...], *,
                scope: str, endpoint: str) -> Projected:
        items = tuple(metadata.items())
        batches = tuple(tuple(message.items()) for message in message_metadata)
        receipt = self._prepare((scope, endpoint, tuple(key for key, _ in items),
                                 tuple(tuple(key for key, _ in batch) for batch in batches)))
        _accept(receipt)
        _, indices, messages, overrides = receipt
        if len(messages) != len(batches) or overrides != (
                ("turn_id", scope), ("artifact_turn_id", scope),
                ("preferred_endpoint_id", endpoint), ("endpoint_fallback_policy", "none")):
            raise _invalid()
        result = _take(items, indices)
        result.update(overrides)
        return result, tuple(_take(batch, selected) for batch, selected in zip(batches, messages))
