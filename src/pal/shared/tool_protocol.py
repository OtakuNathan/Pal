from __future__ import annotations

from pal.shared.result_snapshot import ResultSnapshotRef

from dataclasses import dataclass, field
from enum import Enum
from typing import Annotated, Any, Generic, Literal, Mapping, TypeVar
from uuid import uuid4

from pydantic import BaseModel, ConfigDict, Field, TypeAdapter

from pal.shared.json_values import freeze_json_mapping, thaw_json
from pal.shared.result_rendering import render_structured_for_llm


@dataclass(frozen=True)
class ToolDefinitionIR:
    """Provider-neutral definition exposed to an LLM or another tool caller."""

    name: str
    description: str
    input_schema: Mapping[str, Any]

    def __post_init__(self) -> None:
        if not str(self.name or "").strip():
            raise ValueError("tool name must be non-empty")
        if not isinstance(self.input_schema, Mapping):
            raise TypeError("tool input schema must be an object")
        object.__setattr__(self, "input_schema", freeze_json_mapping(self.input_schema))


@dataclass(frozen=True)
class NativeFrozenTools:
    """Execution's immutable definitions and their owner-issued native batch."""

    definitions: tuple[ToolDefinitionIR, ...]
    handle: object = field(repr=False, compare=False)


@dataclass(frozen=True, init=False)
class ToolCallIR:
    """A well-formed tool invocation. Received calls must already have an id."""

    call_id: str
    name: str
    arguments: Mapping[str, Any] = field(default_factory=dict)

    def __init__(
        self,
        call_id: str,
        name: str,
        arguments: Mapping[str, Any] | None = None,
        *,
        args: Mapping[str, Any] | None = None,
    ) -> None:
        if arguments is not None and args is not None:
            raise TypeError("provide tool arguments once, using arguments or args")
        if not str(call_id or "").strip():
            raise ValueError("tool call id must be non-empty")
        if not str(name or "").strip():
            raise ValueError("tool call name must be non-empty")
        payload = arguments if arguments is not None else args
        if payload is not None and not isinstance(payload, Mapping):
            raise TypeError("tool call arguments must be an object")
        object.__setattr__(self, "call_id", str(call_id))
        object.__setattr__(self, "name", str(name))
        object.__setattr__(self, "arguments", freeze_json_mapping(payload or {}))

    @property
    def args(self) -> dict[str, Any]:
        return thaw_json(self.arguments)


def invoked_tool_alias(call: ToolCallIR) -> str:
    """Actual semantic alias, independent of the indirect call wrapper."""
    value = call.arguments.get("name") if call.name.strip() == "call_tool" else call.name
    return value.strip(" \t\r\n\v\f") if isinstance(value, str) else ""


def new_tool_call(
    call_id: str | None = None,
    name: str = "",
    arguments: Mapping[str, Any] | None = None,
    *,
    args: Mapping[str, Any] | None = None,
) -> ToolCallIR:
    """Create a call at a Pal-owned adapter boundary, generating an id there only."""

    return ToolCallIR(
        call_id=str(call_id or f"call_{uuid4().hex}"),
        name=name,
        arguments=arguments,
        args=args,
    )


@dataclass(frozen=True, slots=True)
class ToolSuccessHint:
    """Cold catalog guidance, bound to the actual result's paired call."""

    alias: str
    body: str

    def __post_init__(self) -> None:
        if type(self.alias) is not str or not self.alias or self.alias != self.alias.strip(" \t\r\n\v\f"):
            raise ValueError("invalid tool success hint alias")
        if type(self.body) is not str or not self.body:
            raise ValueError("invalid tool success hint body")


@dataclass(frozen=True)
class ToolResultIR:
    """Conversation/IPC projection of one completed tool call."""

    call_id: str
    name: str
    content: str
    ok: bool = True
    status: str = "ok"
    structured: Mapping[str, Any] | None = None
    context_delivery: Mapping[str, Any] | None = None
    snapshot_refs: tuple[ResultSnapshotRef, ...] = ()
    replay_result_ref: str = ""
    # Local execution truth even when routine success has no wire metadata.
    effect: EffectOutcome | None = None

    def __post_init__(self) -> None:
        if not str(self.call_id or "").strip():
            raise ValueError("tool result call_id must be non-empty")
        if not str(self.name or "").strip():
            raise ValueError("tool result name must be non-empty")
        if self.structured is not None:
            object.__setattr__(self, "structured", freeze_json_mapping(self.structured))
        if self.context_delivery is not None:
            object.__setattr__(
                self,
                "context_delivery",
                freeze_json_mapping(self.context_delivery),
            )
        object.__setattr__(self, "replay_result_ref", str(self.replay_result_ref or ""))
        if self.effect is not None:
            object.__setattr__(self, "effect", EffectOutcome(self.effect))


@dataclass(frozen=True)
class ToolContextMessageIR:
    """User-authority context emitted after a completed tool-result batch.

    The role is intentionally not configurable: tool handlers may attach
    reference material, but may not promote it to developer or system
    authority.
    """

    content: str
    semantic_kind: str
    metadata: Mapping[str, Any] = field(default_factory=dict)
    artifact_ids: tuple[str, ...] = ()

    def __post_init__(self) -> None:
        if not str(self.content or "").strip():
            raise ValueError("tool context content must be non-empty")
        if not str(self.semantic_kind or "").strip():
            raise ValueError("tool context semantic_kind must be non-empty")
        object.__setattr__(self, "content", str(self.content))
        object.__setattr__(self, "semantic_kind", str(self.semantic_kind))
        object.__setattr__(self, "metadata", freeze_json_mapping(self.metadata))
        if isinstance(self.artifact_ids, str) or any(
            not isinstance(item, str) or not item.strip() for item in self.artifact_ids
        ):
            raise ValueError("tool context artifact_ids must contain non-empty ids")
        object.__setattr__(self, "artifact_ids", tuple(dict.fromkeys(self.artifact_ids)))


class EffectOutcome(str, Enum):
    NONE = "none"
    NOT_STARTED = "not_started"
    NOT_APPLIED = "not_applied"
    APPLIED = "applied"
    UNKNOWN = "unknown"


class RetryDirective(str, Enum):
    CORRECT_INPUT = "correct_input"
    SAFE = "safe"
    RECONCILE_FIRST = "reconcile_first"
    DO_NOT_RETRY = "do_not_retry"


class _StrictProtocolModel(BaseModel):
    model_config = ConfigDict(strict=True, extra="forbid")


class ToolAffordance(_StrictProtocolModel):
    model_config = ConfigDict(strict=True, extra="forbid", frozen=True)

    tool: str
    arguments: dict[str, Any] = Field(default_factory=dict)
    reason: str


T = TypeVar("T")


class CompleteResult(_StrictProtocolModel, Generic[T]):
    kind: Literal["complete"] = "complete"
    output: T
    effect: EffectOutcome
    llm_text: str
    affordances: list[ToolAffordance] = Field(default_factory=list)
    # Short, result-specific recovery guidance that is not expressible as a
    # full tool call; executable next actions belong in affordances.
    recovery_hint: str = ""
    context_delivery: dict[str, Any] | None = Field(default=None, exclude=True)
    output_error: str = Field(default="", exclude=True)
    # Retain an exceptional actual effect that contradicts the declared contract.
    report_effect: bool = Field(default=False, exclude=True)
    snapshot_refs: tuple[ResultSnapshotRef, ...] = Field(default=(), exclude=True)
    replay_result_ref: str = Field(default="", exclude=True)
    context_messages: tuple[ToolContextMessageIR, ...] = Field(default=(), exclude=True)


class RejectedResult(_StrictProtocolModel):
    kind: Literal["rejected"] = "rejected"
    snapshot_refs: tuple[ResultSnapshotRef, ...] = Field(default=(), exclude=True)
    context_messages: tuple[ToolContextMessageIR, ...] = Field(default=(), exclude=True)
    error_code: str
    error: str
    effect: Literal[EffectOutcome.NOT_STARTED] = EffectOutcome.NOT_STARTED
    retry: RetryDirective
    llm_text: str
    affordances: list[ToolAffordance] = Field(default_factory=list)
    recovery_hint: str = ""
    details: dict[str, Any] = Field(default_factory=dict)
    # Explicitly public facts, distinct from owner-private diagnostic details.
    public_error: str = Field(default="", exclude=True)
    public_returncode: int | None = Field(default=None, exclude=True)


class FailedResult(_StrictProtocolModel):
    kind: Literal["failed"] = "failed"
    snapshot_refs: tuple[ResultSnapshotRef, ...] = Field(default=(), exclude=True)
    context_messages: tuple[ToolContextMessageIR, ...] = Field(default=(), exclude=True)
    error_code: str
    error: str
    effect: EffectOutcome
    retry: RetryDirective
    llm_text: str
    affordances: list[ToolAffordance] = Field(default_factory=list)
    recovery_hint: str = ""
    # Owner-reported outcome retained when delivery/output validation fails.
    # These guide reconciliation and are outside the normal-output budget.
    operation_result: str = ""
    effect_receipt: dict[str, Any] = Field(default_factory=dict)
    details: dict[str, Any] = Field(default_factory=dict)
    # Explicitly public facts, distinct from owner-private diagnostic details.
    public_error: str = Field(default="", exclude=True)
    public_returncode: int | None = Field(default=None, exclude=True)


ToolInvocationResult = Annotated[
    CompleteResult[Any] | RejectedResult | FailedResult,
    Field(discriminator="kind"),
]
TOOL_INVOCATION_RESULT_ADAPTER = TypeAdapter(ToolInvocationResult)


@dataclass(frozen=True)
class ToolExecutionResult:
    """Cross-module result returned by execution providers to agent runtimes."""

    name: str
    ok: bool
    llm_text: str
    text: str = ""
    structured: dict[str, Any] | None = None
    call_id: str | None = None
    status: str = ""
    invocation_result: ToolInvocationResult | None = None
    context_delivery: dict[str, Any] | None = None
    snapshot_refs: tuple[ResultSnapshotRef, ...] = ()
    replay_result_ref: str = ""
    context_messages: tuple[ToolContextMessageIR, ...] = ()

    def __post_init__(self) -> None:
        if not str(self.llm_text or ""):
            raise ValueError("ToolExecutionResult.llm_text must be non-empty")
        if not str(self.status or "").strip():
            object.__setattr__(self, "status", "ok" if self.ok else "error")
        object.__setattr__(self, "replay_result_ref", str(self.replay_result_ref or ""))
        object.__setattr__(self, "context_messages", tuple(self.context_messages or ()))


def default_tool_result_text(
    result: Any,
    *,
    fallback_ok: str = "ok",
    fallback_error: str = "error",
) -> str:
    llm_text = str(getattr(result, "llm_text", "") or "")
    if llm_text:
        return llm_text
    text = str(getattr(result, "text", "") or "")
    if text:
        return text
    structured = getattr(result, "structured", None)
    if structured:
        return render_structured_for_llm(structured)
    return fallback_ok if bool(getattr(result, "ok", False)) else fallback_error


__all__ = [
    "CompleteResult",
    "EffectOutcome",
    "FailedResult",
    "RejectedResult",
    "RetryDirective",
    "TOOL_INVOCATION_RESULT_ADAPTER",
    "ToolAffordance",
    "ToolCallIR",
    "ToolContextMessageIR",
    "ToolDefinitionIR",
    "NativeFrozenTools",
    "ToolExecutionResult",
    "ToolInvocationResult",
    "ToolResultIR",
    "ToolSuccessHint",
    "default_tool_result_text",
    "new_tool_call",
]
