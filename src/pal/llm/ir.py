from __future__ import annotations

from dataclasses import dataclass, field, replace
from collections.abc import Callable, Iterator, Sequence
from typing import overload
from enum import StrEnum
import json
from typing import Any, ClassVar, Literal, Mapping, Protocol, TypeAlias, TYPE_CHECKING
from uuid import uuid4

if TYPE_CHECKING:
    from pal.llm.contracts import LLMGenerationResult

from pal.foundation.native_ir_pin import NativeIRPin, NativeIRPinKind, NativeRecoveryBindingPin
from pal.shared.enums import LLMFinishReason
from pal.shared.json_values import freeze_json_mapping
from pal.shared.tool_protocol import (
    ToolCallIR as _ToolCallIR,
    ToolDefinitionIR as _ToolDefinitionIR,
    NativeFrozenTools,
    ToolResultIR as _ToolResultIR,
)


class WireShape(StrEnum):
    GEMINI_INTERACTIONS = "gemini_interactions"
    OPENAI_COMPLETION = "openai_completion"
    OPENAI_RESPONSE = "openai_response"
    ANTHROPIC_MESSAGES = "anthropic_messages"


class ThinkingLevel(StrEnum):
    OFF = "off"
    MINIMAL = "minimal"
    LOW = "low"
    MEDIUM = "medium"
    HIGH = "high"
    XHIGH = "xhigh"
    MAX = "max"


class MessageRole(StrEnum):
    SYSTEM = "system"
    DEVELOPER = "developer"
    USER = "user"
    ASSISTANT = "assistant"
    TOOL = "tool"


class MessageState(StrEnum):
    IN_PROGRESS = "in_progress"
    COMPLETE = "complete"
    INCOMPLETE = "incomplete"


class InstructionScopeIR(StrEnum):
    PERSISTENT = "persistent"
    NEXT_USER_MESSAGE = "next_user_message"


class PromptRegionIR(StrEnum):
    """Provider-neutral cache locality carried with prompt messages."""

    UNSPECIFIED = "unspecified"
    STABLE_SYSTEM = "stable_system"
    SETTLED_HISTORY = "settled_history"
    ACTIVE_INPUT = "active_input"
    ACTIVE_HISTORY = "active_history"
    ACTIVE_DYNAMIC = "active_dynamic"


class LLMResponseDeltaKind(StrEnum):
    TEXT = "text"
    REASONING = "reasoning"
    TOOL_CALL = "tool_call"
    ITEM_COMMITTED = "item_committed"
    STATE = "state"


class LLMResponseItemKind(StrEnum):
    MESSAGE = "message"
    REASONING = "reasoning"
    TOOL_CALL = "tool_call"
    UNKNOWN = "unknown"


@dataclass(frozen=True)
class TextPartIR:
    text: str


@dataclass(frozen=True)
class ImagePartIR:
    source: str
    media_type: str | None = None


@dataclass(frozen=True)
class ArtifactRefPartIR:
    """Stable Pal-owned reference carried in L1 until prompt projection."""

    artifact_id: str
    kind: str = ""
    file_name: str = ""
    summary: str = ""
    status: str = ""
    available_actions: tuple[str, ...] = ()

    def __post_init__(self) -> None:
        if not str(self.artifact_id or "").strip():
            raise ValueError("artifact_id must be non-empty")
        object.__setattr__(self, "available_actions", tuple(self.available_actions))


@dataclass(frozen=True)
class ReasoningPartIR:
    text: str = ""
    redacted: bool = False


ContentPartIR: TypeAlias = (
    TextPartIR
    | ImagePartIR
    | ArtifactRefPartIR
    | ReasoningPartIR
    | _ToolCallIR
    | _ToolResultIR
)


@dataclass(frozen=True, slots=True)
class NativePreviewReceipt:
    pin: NativeIRPin
    sequence: int
    part_count: int
    has_tool_calls: bool
    committed_count: int | None = None  # Absent on legacy native images.

    def __post_init__(self) -> None:
        if (self.pin.kind is not NativeIRPinKind.ASSISTANT_PREVIEW
                or type(self.sequence) is not int or self.sequence <= 0
                or type(self.part_count) is not int or self.part_count < 0
                or type(self.has_tool_calls) is not bool
                or (self.committed_count is not None and
                    (type(self.committed_count) is not int or not 0 <= self.committed_count <= self.sequence))):
            raise ValueError("invalid native assistant preview receipt")


@dataclass(frozen=True, slots=True)
class NativePresentationUpdate:
    """Private resident presentation receipt, never a canonical tool grant."""

    delta_kind: LLMResponseDeltaKind
    text_delta: str
    response_id: str
    preview: NativePreviewReceipt

    def __post_init__(self) -> None:
        if (type(self.delta_kind) is not LLMResponseDeltaKind
                or self.delta_kind is LLMResponseDeltaKind.STATE
                or type(self.text_delta) is not str
                or (self.delta_kind in {LLMResponseDeltaKind.TOOL_CALL, LLMResponseDeltaKind.ITEM_COMMITTED}
                    and self.text_delta)
                or type(self.response_id) is not str or not self.response_id
                or self.preview.committed_count is None):
            raise ValueError("invalid native presentation receipt")

    @property
    def has_semantics(self) -> bool:
        return self.preview.part_count != 0

    @property
    def finish_reason(self) -> LLMFinishReason:
        return LLMFinishReason.TOOL_CALLS if self.preview.has_tool_calls else LLMFinishReason.STOP


@dataclass(frozen=True, slots=True, eq=False)
class NativePreviewMetadata(Mapping[str, Any]):
    """Cold compatibility projection of an immutable native commit prefix."""

    receipt: NativePreviewReceipt
    _read: Callable[[NativeIRPin], tuple[Mapping[str, Any], ...]] = field(repr=False)
    _items: tuple[Mapping[str, Any], ...] | None = field(default=None, init=False, repr=False)

    def __post_init__(self) -> None:
        if self.receipt.committed_count is None:
            raise ValueError("native preview has no committed-item facts")

    @property
    def materialized(self) -> bool:
        return self._items is not None

    def __getitem__(self, key: str) -> Any:
        if key != "committed_items":
            raise KeyError(key)
        if self.receipt.committed_count == 0:
            return ()
        if self._items is None:
            items = self._read(self.receipt.pin)
            if len(items) != self.receipt.committed_count:
                raise RuntimeError("native preview commitment facts changed")
            frozen = tuple(freeze_json_mapping(item) for item in items)
            object.__setattr__(self, "_items", frozen)
            return frozen
        return self._items

    def __len__(self) -> int:
        return 1

    def __iter__(self) -> Iterator[str]:
        return iter(("committed_items",))


@dataclass(frozen=True, slots=True, eq=False)
class NativePreviewParts(Sequence[ContentPartIR]):
    """Immutable native preview; only a compatibility consumer reads parts."""

    receipt: NativePreviewReceipt
    _read: Callable[[NativeIRPin], tuple[ContentPartIR, ...]] = field(repr=False)
    _parts: tuple[ContentPartIR, ...] | None = field(default=None, init=False, repr=False)

    @property
    def materialized(self) -> bool:
        return self._parts is not None

    def _materialize(self) -> tuple[ContentPartIR, ...]:
        if self._parts is None:
            parts = self._read(self.receipt.pin)
            if (len(parts) != self.receipt.part_count
                    or any(isinstance(part, _ToolCallIR) for part in parts) != self.receipt.has_tool_calls):
                raise RuntimeError("native preview facts changed")
            object.__setattr__(self, "_parts", parts)
            return parts
        return self._parts

    def __len__(self) -> int:
        return self.receipt.part_count

    @overload
    def __getitem__(self, index: int) -> ContentPartIR: ...
    @overload
    def __getitem__(self, index: slice) -> tuple[ContentPartIR, ...]: ...
    def __getitem__(self, index: int | slice) -> ContentPartIR | tuple[ContentPartIR, ...]:
        return self._materialize()[index]

    def __iter__(self) -> Iterator[ContentPartIR]:
        return iter(self._materialize())

    def __eq__(self, other: object) -> bool:
        if other is self:
            return True
        if isinstance(other, Sequence):
            return tuple(self) == tuple(other)
        return NotImplemented

    def __repr__(self) -> str:
        return f"NativePreviewParts(sequence={self.receipt.sequence}, parts={len(self)})"


@dataclass(frozen=True, slots=True)
class NativeCallLocator:
    call_id: str
    part_index: int

    def __post_init__(self) -> None:
        if type(self.call_id) is not str or not self.call_id or type(self.part_index) is not int or self.part_index < 0:
            raise ValueError("invalid native tool call locator")


@dataclass(frozen=True, slots=True)
class NativeTerminalPartsReceipt:
    pin: NativeIRPin
    part_count: int
    text: str
    reasoning_text: str
    calls: tuple[NativeCallLocator, ...]

    def __post_init__(self) -> None:
        if type(self.text) is not str or type(self.reasoning_text) is not str:
            raise ValueError("invalid native terminal parts receipt")
        _validate_terminal_index(self.pin, self.part_count, self.calls)


def _validate_terminal_index(pin: NativeIRPin, count: int, calls: tuple[NativeCallLocator, ...]) -> None:
    if pin.kind is not NativeIRPinKind.RESPONSE or type(count) is not int or count < 0 or type(calls) is not tuple:
        raise ValueError("invalid native terminal parts receipt")
    ids: set[str] = set()
    prior = -1
    for call in calls:
        if type(call) is not NativeCallLocator or call.call_id in ids or not prior < call.part_index < count:
            raise ValueError("invalid native terminal tool locators")
        ids.add(call.call_id)
        prior = call.part_index


@dataclass(frozen=True, slots=True)
class NativeIndexedTerminalReceipt:
    pin: NativeIRPin
    part_count: int
    answer_bytes: int
    reasoning_bytes: int
    calls: tuple[NativeCallLocator, ...]
    nonblank_answer: bool | None = None
    _answer: str | None = field(default=None, init=False, compare=False, repr=False)
    _reasoning: str | None = field(default=None, init=False, compare=False, repr=False)

    def __post_init__(self) -> None:
        _validate_terminal_index(self.pin, self.part_count, self.calls)
        if (type(self.answer_bytes) is not int or self.answer_bytes < 0
                or type(self.reasoning_bytes) is not int or self.reasoning_bytes < 0):
            raise ValueError("invalid native terminal text extent")
        if self.nonblank_answer is not None and (type(self.nonblank_answer) is not bool
                or (self.nonblank_answer and not self.answer_bytes)):
            raise ValueError("invalid native answer classification")

    @property
    def text(self) -> str:
        value = self._answer
        if value is None:
            value = self.pin.read_response_text(False, self.answer_bytes)
            object.__setattr__(self, "_answer", value)
        return value

    @property
    def reasoning_text(self) -> str:
        value = self._reasoning
        if value is None:
            value = self.pin.read_response_text(True, self.reasoning_bytes)
            object.__setattr__(self, "_reasoning", value)
        return value


def _native_assistant_part(value: Mapping[str, Any]) -> ContentPartIR:
    kind = value["kind"]
    if kind == "text" and type(value["text"]) is str:
        return TextPartIR(value["text"])
    if kind == "reasoning" and type(value["text"]) is str and type(value["redacted"]) is bool:
        return ReasoningPartIR(value["text"], value["redacted"])
    if kind == "image" and type(value["source"]) is str:
        media_type = value.get("media_type")
        if media_type is None or type(media_type) is str:
            return ImagePartIR(value["source"], media_type or None)
    if kind == "tool_call" and type(value["call_id"]) is str and type(value["name"]) is str and isinstance(value["arguments"], Mapping):
        return _ToolCallIR(value["call_id"], value["name"], value["arguments"])
    raise ValueError("invalid detached native assistant part")


@dataclass(frozen=True, slots=True, eq=False)
class NativeToolCallSequence(Sequence[_ToolCallIR]):
    """Only the addressed tool Facade reads its exact argument value."""

    receipt: NativeTerminalPartsReceipt | NativeIndexedTerminalReceipt
    _cache: dict[int, _ToolCallIR] = field(default_factory=dict, init=False, repr=False)

    def __len__(self) -> int:
        return len(self.receipt.calls)

    def call_id_at(self, index: int) -> str:
        return self.receipt.calls[index].call_id

    def accepted_locator(self, index: int, value: _ToolCallIR) -> NativeCallLocator | None:
        """Prove this facade call came from this exact immutable receipt."""
        if self._cache.get(index) is value:
            return self.receipt.calls[index]
        return None

    def _seed(self, index: int, value: _ToolCallIR) -> None:
        if value.call_id != self.call_id_at(index) or (index in self._cache and self._cache[index] != value):
            raise RuntimeError("native tool call cache identity changed")
        self._cache[index] = value

    def _read(self, index: int) -> _ToolCallIR:
        if index in self._cache:
            return self._cache[index]
        locator = self.receipt.calls[index]
        name, arguments = self.receipt.pin.read_tool_value(locator.part_index, locator.call_id)
        value = _ToolCallIR(locator.call_id, name, arguments)
        self._seed(index, value)
        return value

    @overload
    def __getitem__(self, index: int) -> _ToolCallIR: ...
    @overload
    def __getitem__(self, index: slice) -> tuple[_ToolCallIR, ...]: ...
    def __getitem__(self, index: int | slice) -> _ToolCallIR | tuple[_ToolCallIR, ...]:
        if isinstance(index, slice):
            return tuple(self._read(i) for i in range(len(self))[index])
        return self._read(range(len(self))[index])

    def __iter__(self) -> Iterator[_ToolCallIR]:
        for index in range(len(self)):
            yield self._read(index)

    def __eq__(self, other: object) -> bool:
        if other is self:
            return True
        if isinstance(other, Sequence):
            return tuple(self) == tuple(other)
        return NotImplemented

    @property
    def materialized_count(self) -> int:
        return len(self._cache)


@dataclass(frozen=True, slots=True, eq=False)
class NativeTerminalParts(Sequence[ContentPartIR]):
    """Immutable semantic facts and an explicit cold complete parts reader."""

    receipt: NativeTerminalPartsReceipt | NativeIndexedTerminalReceipt
    _parts: tuple[ContentPartIR, ...] | None = field(default=None, init=False, repr=False)
    _calls: NativeToolCallSequence = field(init=False, repr=False)

    def __post_init__(self) -> None:
        object.__setattr__(self, "_calls", NativeToolCallSequence(self.receipt))

    @property
    def materialized(self) -> bool:
        return self._parts is not None

    @property
    def call_view(self) -> NativeToolCallSequence:
        return self._calls

    def _materialize(self) -> tuple[ContentPartIR, ...]:
        if self._parts is None:
            raw = json.loads(self.receipt.pin.read_response_parts())
            if type(raw) is not list:
                raise ValueError("native response parts must be an array")
            parts = tuple(_native_assistant_part(part) for part in raw)
            calls = tuple((part.call_id, i) for i, part in enumerate(parts) if isinstance(part, _ToolCallIR))
            if (len(parts) != self.receipt.part_count
                    or "".join(part.text for part in parts if isinstance(part, TextPartIR)) != self.receipt.text
                    or "".join(part.text for part in parts if isinstance(part, ReasoningPartIR)) != self.receipt.reasoning_text
                    or calls != tuple((call.call_id, call.part_index) for call in self.receipt.calls)):
                raise RuntimeError("native terminal parts facts changed")
            for index, locator in enumerate(self.receipt.calls):
                part = parts[locator.part_index]
                if not isinstance(part, _ToolCallIR):
                    raise RuntimeError("native terminal tool locator changed")
                self._calls._seed(index, part)
            object.__setattr__(self, "_parts", parts)
        return self._parts

    def __len__(self) -> int:
        return self.receipt.part_count

    @overload
    def __getitem__(self, index: int) -> ContentPartIR: ...
    @overload
    def __getitem__(self, index: slice) -> tuple[ContentPartIR, ...]: ...
    def __getitem__(self, index: int | slice) -> ContentPartIR | tuple[ContentPartIR, ...]:
        return self._materialize()[index]

    def __iter__(self) -> Iterator[ContentPartIR]:
        return iter(self._materialize())

    def __eq__(self, other: object) -> bool:
        if other is self:
            return True
        if isinstance(other, Sequence):
            return tuple(self) == tuple(other)
        return NotImplemented

    def __repr__(self) -> str:
        return f"NativeTerminalParts(count={len(self)}, calls={len(self._calls)}, materialized={self.materialized})"


@dataclass(frozen=True, slots=True)
class NativeReplayReceipt:
    """Exact shape-certified replay identity backed by a detached native response."""
    pin: NativeIRPin
    wire_shape: WireShape
    endpoint_id: str
    model_id: str
    has_source: bool

    def __post_init__(self) -> None:
        if (self.pin.kind is not NativeIRPinKind.RESPONSE or type(self.wire_shape) is not WireShape
                or type(self.endpoint_id) is not str or not self.endpoint_id.strip()
                or type(self.model_id) is not str or not self.model_id.strip()
                or type(self.has_source) is not bool):
            raise ValueError("invalid native replay receipt")


@dataclass(frozen=True, slots=True, eq=False)
class NativeReplayPayload(Mapping[str, Any]):
    """Cold compatibility reader; the shape's immutable replay stays native."""
    receipt: NativeReplayReceipt
    source: bool
    _payload: Mapping[str, Any] | None = field(default=None, init=False, repr=False)

    def __post_init__(self) -> None:
        if type(self.source) is not bool or (self.source and not self.receipt.has_source):
            raise ValueError("invalid native replay member")

    @property
    def materialized(self) -> bool:
        return self._payload is not None

    def _materialize(self) -> Mapping[str, Any]:
        if self._payload is None:
            payload = json.loads(self.receipt.pin.read_response_replay(self.source))
            if not isinstance(payload, Mapping):
                raise ValueError("native replay member is not an object")
            object.__setattr__(self, "_payload", freeze_json_mapping(payload))
        return self._payload

    def materialize(self) -> Mapping[str, Any]:
        """Explicit compatibility value read (never a native authority)."""
        return self._materialize()

    def __contains__(self, key: object) -> bool:
        if self._payload is not None:
            return key in self._payload
        if type(key) is str:
            found = self.receipt.pin.response_replay_contains(self.source, key)
            if found is not None:
                return found
        return key in self._materialize()

    def __getitem__(self, key: str) -> Any:
        return self._materialize()[key]

    def __iter__(self) -> Iterator[str]:
        return iter(self._materialize())

    def __len__(self) -> int:
        return len(self._materialize())

    def __repr__(self) -> str:
        return f"NativeReplayPayload(shape={self.receipt.wire_shape.value!r}, source={self.source}, materialized={self.materialized})"


@dataclass(frozen=True, slots=True, eq=False)
class NativeCompactOutput:
    pin: NativeIRPin
    _items: tuple[Mapping[str, Any], ...] | None = field(default=None, init=False, repr=False)

    def __post_init__(self) -> None:
        if type(self.pin) is not NativeIRPin or self.pin.kind is not NativeIRPinKind.COMPACT_OUTPUT:
            raise ValueError("invalid native compact proposal")

    def materialize(self) -> tuple[Mapping[str, Any], ...]:
        if self._items is None:
            items = json.loads(self.pin.read_compact_output())
            object.__setattr__(self, "_items", tuple(freeze_json_mapping(item) for item in items))
        assert self._items is not None
        return self._items


@dataclass(frozen=True, slots=True, eq=False)
class NativeCompactPrefix:
    handle: object = field(repr=False)
    read: Callable[[object], str] = field(repr=False)
    choose_successor: Callable[[object, object], bool] = field(repr=False)
    _items: tuple[Mapping[str, Any], ...] | None = field(default=None, init=False, repr=False)

    def materialize(self) -> tuple[Mapping[str, Any], ...]:
        if self._items is None:
            items = json.loads(self.read(self.handle))
            object.__setattr__(self, "_items", tuple(freeze_json_mapping(item) for item in items))
        assert self._items is not None
        return self._items


@dataclass(frozen=True, slots=True, eq=False)
class NativeCompactMarker(Mapping[str, Any]):
    fields: Mapping[str, Any]
    prefix: NativeCompactPrefix

    def __post_init__(self) -> None:
        fields = freeze_json_mapping(self.fields)
        if fields.get("covered_prefix") != ():
            raise ValueError("expected an empty compact prefix slot")
        object.__setattr__(self, "fields", fields)

    def __getitem__(self, key: str) -> Any:
        return self.prefix.materialize() if key == "covered_prefix" else self.fields[key]

    def __iter__(self) -> Iterator[str]:
        return iter(self.fields)

    def __len__(self) -> int:
        return len(self.fields)

    def __contains__(self, key: object) -> bool:
        return key in self.fields


@dataclass(frozen=True, slots=True, eq=False)
class NativeSealedCompactMarker(Mapping[str, Any]):
    """Opaque native marker; portable readers materialize fields on demand."""
    handle: object = field(repr=False)
    endpoint: str
    model: str
    read_fields: Callable[[object], str] = field(repr=False)
    read_prefix: Callable[[object], str] = field(repr=False)
    _fields: Mapping[str, Any] | None = field(default=None, init=False, repr=False)
    _prefix: tuple[Mapping[str, Any], ...] | None = field(default=None, init=False, repr=False)

    def __post_init__(self) -> None:
        if self.handle is None or not self.endpoint or not self.model:
            raise ValueError("invalid sealed compact marker")

    def _read_fields(self) -> Mapping[str, Any]:
        if self._fields is None:
            object.__setattr__(self, "_fields", freeze_json_mapping(json.loads(self.read_fields(self.handle))))
        assert self._fields is not None
        return self._fields

    def __getitem__(self, key: str) -> Any:
        if key != "covered_prefix":
            return self._read_fields()[key]
        if self._prefix is None:
            items = json.loads(self.read_prefix(self.handle))
            object.__setattr__(self, "_prefix", tuple(freeze_json_mapping(item) for item in items))
        assert self._prefix is not None
        return self._prefix

    def __iter__(self) -> Iterator[str]:
        return iter(self._read_fields())

    def __len__(self) -> int:
        return len(self._read_fields())

    def __contains__(self, key: object) -> bool:
        return key in self._read_fields()


@dataclass(frozen=True, slots=True, eq=False)
class NativeCompactPayload(Mapping[str, Any]):
    body: NativeCompactOutput
    marker: Mapping[str, Any]

    def __post_init__(self) -> None:
        if type(self.body) is not NativeCompactOutput:
            raise ValueError("missing compact output")
        if type(self.marker) not in (NativeCompactMarker, NativeSealedCompactMarker):
            object.__setattr__(self, "marker", freeze_json_mapping(self.marker))

    def seed_fields(self, *, prefix_pins: bool) -> tuple[Mapping[str, Any], object]:
        if prefix_pins and isinstance(self.marker, NativeSealedCompactMarker):
            return {}, (self.body.pin.handle, self.marker.handle)
        if prefix_pins and isinstance(self.marker, NativeCompactMarker):
            return self.marker.fields, (self.body.pin.handle, self.marker.prefix.handle)
        return self.marker, self.body.pin.handle

    def __getitem__(self, key: str) -> Any:
        if key == "output":
            return self.body.materialize()
        if key == "_pal_compaction":
            return self.marker
        raise KeyError(key)

    def __iter__(self) -> Iterator[str]:
        return iter(("output", "_pal_compaction"))

    def __contains__(self, key: object) -> bool:
        return key in ("output", "_pal_compaction")

    def __len__(self) -> int:
        return 2


@dataclass(frozen=True)
class ReplayEnvelope:
    wire_shape: WireShape
    endpoint_id: str
    model_id: str
    payload: Mapping[str, Any]
    source_payload: Mapping[str, Any] | None = None

    def __post_init__(self) -> None:
        object.__setattr__(self, "wire_shape", WireShape(self.wire_shape))
        if not str(self.endpoint_id or "").strip():
            raise ValueError("replay endpoint_id must be non-empty")
        if not str(self.model_id or "").strip():
            raise ValueError("replay model_id must be non-empty")
        if not isinstance(self.payload, Mapping):
            raise TypeError("replay payload must be an object")
        if type(self.payload) is NativeCompactPayload and self.wire_shape is WireShape.OPENAI_RESPONSE and self.source_payload is None:
            return
        if type(self.payload) is NativeReplayPayload:
            receipt = self.payload.receipt
            exact = (not self.payload.source and receipt.wire_shape == self.wire_shape
                     and receipt.endpoint_id == self.endpoint_id and receipt.model_id == self.model_id
                     and (self.source_payload is not None) == receipt.has_source
                     and (self.source_payload is None or (type(self.source_payload) is NativeReplayPayload
                         and self.source_payload.receipt is receipt and self.source_payload.source)))
            if exact:
                return
            # An authored replay rebinding/source replacement is an explicit
            # compatibility transformation. Detach the value, never carry the
            # original native certification into the new binding. The native
            # terminal factory rejects a receipt that lost its certificate.
        object.__setattr__(self, "payload", freeze_json_mapping(self.payload))
        if self.source_payload is not None:
            object.__setattr__(self, "source_payload", freeze_json_mapping(self.source_payload))

    def matches(self, *, wire_shape: WireShape, endpoint_id: str, model_id: str) -> bool:
        return (
            self.wire_shape == wire_shape
            and self.endpoint_id == str(endpoint_id)
            and self.model_id == str(model_id)
        )


@dataclass(frozen=True)
class LLMMessageIR:
    role: MessageRole
    parts: tuple[ContentPartIR, ...] | NativePreviewParts | NativeTerminalParts = ()
    message_id: str = field(default_factory=lambda: str(uuid4()))
    state: MessageState = MessageState.COMPLETE
    semantic_kind: str = ""
    prompt_region: PromptRegionIR = PromptRegionIR.UNSPECIFIED
    replay: ReplayEnvelope | None = None
    metadata: Mapping[str, Any] = field(default_factory=dict)
    instruction_scope: InstructionScopeIR = InstructionScopeIR.PERSISTENT
    # Compatibility facade for a native owner record, never model input.
    provider_diagnostics: Mapping[str, Any] | None = field(default=None, kw_only=True, repr=False)
    # Owner-issued native response provenance. init=False deliberately
    # strips the pin from dataclasses.replace (any authored transformation).
    native_response_pin: NativeIRPin | None = field(default=None, init=False, compare=False, repr=False)

    def __post_init__(self) -> None:
        object.__setattr__(self, "role", MessageRole(self.role))
        object.__setattr__(self, "state", MessageState(self.state))
        object.__setattr__(self, "prompt_region", PromptRegionIR(self.prompt_region))
        object.__setattr__(self, "instruction_scope", InstructionScopeIR(self.instruction_scope))
        # Domain-specific StrEnum values are accepted at the authoring
        # boundary, but the durable/LLM IR owns the canonical primitive.
        # Do not let Python subclasses leak into the strict journal codec.
        if not isinstance(self.semantic_kind, str):
            raise TypeError("semantic_kind must be a string")
        object.__setattr__(self, "semantic_kind", str(self.semantic_kind))
        if self.instruction_scope == InstructionScopeIR.NEXT_USER_MESSAGE and (
                self.role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER} or not self.parts
                or any(not isinstance(part, TextPartIR) for part in self.parts)):
            raise ValueError("turn-scoped instructions must be nonempty system/developer text")
        if not str(self.message_id or "").strip():
            raise ValueError("message_id must be non-empty")
        native_preview = (type(self.parts) is NativePreviewParts and self.role == MessageRole.ASSISTANT
                          and self.state == MessageState.IN_PROGRESS and self.replay is None
                          and self.instruction_scope == InstructionScopeIR.PERSISTENT)
        if not (native_preview and type(self.metadata) is NativePreviewMetadata
                and type(self.parts) is NativePreviewParts and self.metadata.receipt is self.parts.receipt):
            metadata = self.metadata
            diagnostics = self.provider_diagnostics
            if self.role is MessageRole.ASSISTANT and "provider_response_metadata" in metadata:
                metadata = dict(metadata)
                if diagnostics is not None:
                    raise ValueError("duplicate provider diagnostic record")
                diagnostics = metadata.pop("provider_response_metadata")
                if not isinstance(diagnostics, Mapping):
                    raise ValueError("invalid provider diagnostic record")
            if diagnostics is not None:
                if self.role is not MessageRole.ASSISTANT or not isinstance(diagnostics, Mapping):
                    raise ValueError("invalid provider diagnostic record")
                object.__setattr__(self, "provider_diagnostics", freeze_json_mapping(diagnostics))
            object.__setattr__(self, "metadata", freeze_json_mapping(metadata))
        if native_preview:
            return
        if (type(self.parts) is NativeTerminalParts and self.role == MessageRole.ASSISTANT
                and self.state == MessageState.COMPLETE and self.instruction_scope == InstructionScopeIR.PERSISTENT):
            return
        object.__setattr__(self, "parts", tuple(self.parts))
        for part in self.parts:
            if isinstance(part, ReasoningPartIR) and self.role != MessageRole.ASSISTANT:
                raise ValueError("reasoning is only valid on assistant messages")
            if isinstance(part, _ToolCallIR) and self.role != MessageRole.ASSISTANT:
                raise ValueError("tool calls are only valid on assistant messages")
            if isinstance(part, _ToolResultIR) and self.role != MessageRole.TOOL:
                raise ValueError("tool results are only valid on tool messages")
            if isinstance(part, ArtifactRefPartIR) and self.role != MessageRole.USER:
                raise ValueError("artifact references are only valid on user messages")
        if self.replay is not None and self.role != MessageRole.ASSISTANT:
            raise ValueError("wire replay is only valid on assistant messages")

    @property
    def has_certified_native_replay(self) -> bool:
        return (self.native_response_pin is not None and self.replay is not None
                and type(self.replay.payload) is NativeReplayPayload
                and self.replay.payload.receipt.pin is self.native_response_pin)

    @property
    def answer_source(self) -> str | NativeIndexedTerminalReceipt:
        """Retain the certified native answer until a presentation reader needs it."""
        if type(self.parts) is NativeTerminalParts and self.native_response_pin is not None:
            receipt = self.parts.receipt
            if receipt.pin is not self.native_response_pin:
                raise ValueError("accepted terminal parts pin changed")
            if type(receipt) is NativeIndexedTerminalReceipt:
                return receipt if receipt.answer_bytes else ""
        return self.text

    @property
    def has_nonblank_answer(self) -> bool:
        answer = self.answer_source
        if isinstance(answer, str):
            return bool(answer.strip())
        if answer.nonblank_answer is None:  # Previous terminal-index receipt.
            return bool(answer.text.strip())
        return answer.nonblank_answer

    @property
    def text(self) -> str:
        if type(self.parts) is NativeTerminalParts:
            return self.parts.receipt.text
        return "".join(
            part.text if isinstance(part, TextPartIR) else part.content
            for part in self.parts
            if isinstance(part, (TextPartIR, _ToolResultIR))
        )

    @property
    def reasoning_text(self) -> str:
        if type(self.parts) is NativeTerminalParts:
            return self.parts.receipt.reasoning_text
        return "".join(part.text for part in self.parts if isinstance(part, ReasoningPartIR))

    @property
    def has_tool_calls(self) -> bool:
        if type(self.parts) is NativeTerminalParts:
            return bool(self.parts.receipt.calls)
        if type(self.parts) is NativePreviewParts:
            return self.parts.receipt.has_tool_calls
        return any(isinstance(part, _ToolCallIR) for part in self.parts)

    @property
    def tool_call_ids(self) -> tuple[str, ...]:
        if type(self.parts) is NativeTerminalParts:
            return tuple(call.call_id for call in self.parts.receipt.calls)
        return tuple(call.call_id for call in self.tool_calls)

    @property
    def tool_call_view(self) -> Sequence[_ToolCallIR]:
        if type(self.parts) is NativeTerminalParts:
            return self.parts.call_view
        return self.tool_calls

    @property
    def tool_calls(self) -> tuple[_ToolCallIR, ...]:
        if type(self.parts) is NativeTerminalParts:
            return tuple(self.parts.call_view)
        return tuple(part for part in self.parts if isinstance(part, _ToolCallIR))


def authored_tool_context(message: LLMMessageIR) -> bool:
    if message.role is not MessageRole.USER or message.replay is not None:
        return False
    if message.semantic_kind != "reference" and not (
        message.semantic_kind == "runtime_context_skill" and message.metadata.get("pal_authored") is True
    ):
        return False
    call = message.metadata.get("source_tool_call_id")
    name = message.metadata.get("source_tool_name")
    if not isinstance(call, str) or not call or not isinstance(name, str) or not name:
        return False
    prefix = f"tool-context:{call}:"
    if not message.message_id.startswith(prefix):
        return False
    suffix = message.message_id[len(prefix):]
    return bool(suffix and suffix.isascii() and suffix.isdecimal())


@dataclass(frozen=True)
class GenerationPolicyIR:
    max_output_tokens: int
    temperature: float | None = None
    thinking_level: ThinkingLevel | None = None
    thinking_budget_tokens: int | None = None
    tool_choice: str = "auto"
    thinking_selection: Literal["configured", "lowest_supported"] = "configured"
    reasoning_context: Literal["auto", "current_turn", "all_turns"] | None = None
    # Owner-issued effective settings; a new authored policy has no pin.
    native_policy_pin: ClassVar[object | None] = None

    def __post_init__(self) -> None:
        if self.reasoning_context not in {None, "auto", "current_turn", "all_turns"}:
            raise ValueError("invalid reasoning_context")
        if self.thinking_selection not in {"configured", "lowest_supported"}:
            raise ValueError("invalid thinking_selection")
        if self.thinking_budget_tokens is not None and (
            type(self.thinking_budget_tokens) is not int
            or self.thinking_budget_tokens <= 0
        ):
            raise ValueError("thinking_budget_tokens must be a positive integer")
        if int(self.max_output_tokens) <= 0:
            raise ValueError("max_output_tokens must be positive")
        object.__setattr__(self, "max_output_tokens", int(self.max_output_tokens))
        if self.thinking_level is not None:
            object.__setattr__(
                self,
                "thinking_level",
                ThinkingLevel(self.thinking_level),
            )


@dataclass(frozen=True, slots=True)
class NativeHistoryFacts:
    """Detached shape-admission facts published with an immutable table token."""
    has_image: bool
    has_native_window: bool
    unbound_reasoning: bool
    effort_update: bool
    replay_bindings: tuple[tuple[str, str, str], ...]
    scoped_instruction: bool = False
    compact_scope_clean: bool = False


@dataclass(frozen=True, slots=True, eq=False)
class NativeFrozenPreamble:
    """Raw budget input and sanitized wire input for the same immutable epoch."""
    messages: tuple[LLMMessageIR, ...]
    handle: object = field(repr=False)
    wire_handle: object | None = field(repr=False)
    plain_instruction: bool


@dataclass(frozen=True, slots=True)
class NativeHistoryRange:
    """Exact owning range of a selected batch; optional warm-suffix region."""
    batch: NativeHistoryBatch | NativeCompactBatch
    first: int
    count: int
    region: PromptRegionIR | None = None

    def __post_init__(self) -> None:
        if (type(self.first) is not int or type(self.count) is not int or self.first < 0 or self.count <= 0
                or self.first + self.count > len(self.batch.message_ids)
                or (self.region is not None and self.region is not PromptRegionIR.ACTIVE_DYNAMIC)):
            raise ValueError("invalid native history range")


@dataclass(frozen=True, slots=True)
class NativeAuthoredHistoryRange:
    """Authored fields or owner-pinned messages, with an explicit wire view."""
    raw: tuple[LLMMessageIR, ...]
    wire: tuple[LLMMessageIR, ...]
    compact_scope_clean: bool

    def __post_init__(self) -> None:
        if not self.raw or tuple(m.message_id for m in self.raw) != tuple(m.message_id for m in self.wire):
            raise ValueError("authored history range identities differ")


NativeRangeInput: TypeAlias = NativeHistoryRange | NativeAuthoredHistoryRange
class NativeRangeComposer(Protocol):
    @property
    def supports_pinned_messages(self) -> bool: ...
    @property
    def supports_warm_suffix(self) -> bool: ...
    def plan_warm_suffix(self, batches: tuple[NativeHistoryBatch, ...], left: tuple[str, ...] | None,
                         prefix: tuple[str, ...] | None, anchor: str,
                         continuity_source: str) -> tuple[tuple[int, int, int], ...] | None: ...
    def __call__(self, ranges: tuple[NativeRangeInput, ...],
                 reader: Callable[[], tuple[LLMMessageIR, ...]]) -> NativeRightMessages: ...


@dataclass(frozen=True, slots=True)
class NativeHistoryBatch:
    """Exact immutable native table value, not a Python-owned message copy."""
    table_id: int
    record_token: int
    message_ids: tuple[str, ...]
    handle: object = field(compare=False, repr=False)
    facts: NativeHistoryFacts | None = None
    read_conversation_ids: Callable[[object], tuple[str, ...]] | None = field(default=None, compare=False, repr=False)
    raw_handle: object | None = field(default=None, compare=False, repr=False)
    compose_ranges: NativeRangeComposer | None = field(default=None, compare=False, repr=False)

    def __post_init__(self) -> None:
        if self.table_id <= 0 or self.record_token <= 0 or self.handle is None:
            raise ValueError("invalid native history batch receipt")
        object.__setattr__(self, "message_ids", tuple(self.message_ids))
        if len(set(self.message_ids)) != len(self.message_ids):
            raise ValueError("duplicate native history message identities")


@dataclass(frozen=True, slots=True, eq=False)
class NativeHistorySeries:
    """One immutable settled selection, sealed by the native table owner."""

    batches: tuple[NativeHistoryBatch, ...]
    handle: object = field(repr=False)
    facts: NativeHistoryFacts
    message_count: int

    def __post_init__(self) -> None:
        if (self.handle is None or type(self.message_count) is not int
                or self.message_count != sum(len(batch.message_ids) for batch in self.batches)
                or any(batch.facts is None or batch.raw_handle is not None for batch in self.batches)):
            raise ValueError("invalid native settled series receipt")

    def leading_count(self, batches: tuple[NativeHistoryBatch, ...]) -> int:
        if batches is self.batches:
            return 0
        count = len(batches) - len(self.batches)
        if count < 0 or any(a is not b for a, b in zip(batches[count:], self.batches)):
            raise ValueError("native series does not own the selected suffix")
        return count


@dataclass(frozen=True, slots=True, eq=False)
class NativeCompactBatch:
    """One frozen cut with coextensive logical and provider-facing inputs."""
    message_ids: tuple[str, ...]
    handle: object = field(repr=False)
    raw_handle: object = field(repr=False)
    facts: NativeHistoryFacts
    read_conversation_ids: Callable[[object], tuple[str, ...]] | None = field(repr=False)
    insert_seed: Callable[[LLMMessageIR], NativeRightMessages] | None = field(default=None, repr=False)
    compose_ranges: NativeRangeComposer | None = field(default=None, repr=False)


@dataclass(frozen=True, slots=True, eq=False)
class NativeRightMessages(Sequence[LLMMessageIR]):
    """One native batch followed by an externally authored message suffix."""

    batch: NativeHistoryBatch | NativeCompactBatch
    tail: tuple[LLMMessageIR, ...]
    _read_active: Callable[[], tuple[LLMMessageIR, ...]] = field(repr=False)
    _active: tuple[LLMMessageIR, ...] | None = field(default=None, init=False, repr=False)

    def __post_init__(self) -> None:
        if self.batch.facts is None:
            raise ValueError("native message batch lacks admission facts")
        object.__setattr__(self, "tail", tuple(self.tail))

    @property
    def materialized(self) -> bool:
        return self._active is not None

    def _materialize(self) -> tuple[LLMMessageIR, ...]:
        if self._active is None:
            value = self._read_active()
            if tuple(m.message_id for m in value) != self.batch.message_ids:
                raise RuntimeError("native message batch materialization changed")
            object.__setattr__(self, "_active", value)
            return value
        return self._active

    def with_tail(self, tail: tuple[LLMMessageIR, ...]) -> "NativeRightMessages":
        view = NativeRightMessages(self.batch, tail, self._read_active)
        object.__setattr__(view, "_active", self._active)
        return view

    def prefix_with_suffix(self, count: int, suffix: tuple[LLMMessageIR, ...]) -> NativeRightMessages | tuple[LLMMessageIR, ...]:
        pinned = len(self.batch.message_ids)
        if not 0 <= count <= len(self):
            raise ValueError("native right prefix exceeds source")
        if count < pinned:
            if count == 0:
                return suffix
            composer = self.batch.compose_ranges
            if composer is not None:
                selected = composer((NativeHistoryRange(self.batch, 0, count),),
                                    lambda: self._materialize()[:count])
                return selected.with_tail(suffix)
            return (*self[:count], *suffix)
        return self.with_tail((*self.tail[:count - pinned], *suffix))

    def message_ids(self) -> tuple[str, ...]:
        return (*self.batch.message_ids, *(message.message_id for message in self.tail))

    def message_id_at(self, index: int) -> str:
        if not 0 <= index < len(self):
            raise IndexError(index)
        count = len(self.batch.message_ids)
        return self.batch.message_ids[index] if index < count else self.tail[index - count].message_id

    def __len__(self) -> int:
        return len(self.batch.message_ids) + len(self.tail)

    @overload
    def __getitem__(self, index: int) -> LLMMessageIR: ...
    @overload
    def __getitem__(self, index: slice) -> tuple[LLMMessageIR, ...]: ...
    def __getitem__(self, index: int | slice) -> LLMMessageIR | tuple[LLMMessageIR, ...]:
        prefix = len(self.batch.message_ids)
        if isinstance(index, slice):
            start, stop, step = index.indices(len(self))
            if step == 1:
                if stop <= start:
                    return ()
                if start >= prefix:
                    return self.tail[start - prefix:stop - prefix]
            return (*self._materialize(), *self.tail)[index]
        if index < 0:
            index += len(self)
        if not 0 <= index < len(self):
            raise IndexError(index)
        return self._materialize()[index] if index < prefix else self.tail[index - prefix]

    def __iter__(self) -> Iterator[LLMMessageIR]:
        yield from self._materialize()
        yield from self.tail

    def __eq__(self, other: object) -> bool:
        if other is self:
            return True
        if isinstance(other, Sequence):
            return tuple(self) == tuple(other)
        return NotImplemented

    def __repr__(self) -> str:
        return f"NativeRightMessages(active={len(self.batch.message_ids)}, tail={len(self.tail)})"


@dataclass(frozen=True, slots=True, eq=False, init=False)
class NativeProjectedMessages(Sequence[LLMMessageIR]):
    """An immutable native prefix plus local R, with an explicit lazy view.

    Native admission consumes the batch pins and exact identities; only an
    actual compatibility reader of the settled span invokes the materializer.
    """

    _preamble: tuple[LLMMessageIR, ...]
    _batches: tuple[NativeHistoryBatch, ...]
    _right: tuple[LLMMessageIR, ...] | NativeRightMessages
    _read_left: Callable[[], tuple[LLMMessageIR, ...]]
    _left: tuple[LLMMessageIR, ...] | None
    _prefix_count: int
    _settled_series: NativeHistorySeries | None
    _series_offset: int

    def __init__(self, preamble: tuple[LLMMessageIR, ...], batches: tuple[NativeHistoryBatch, ...],
                 right: tuple[LLMMessageIR, ...] | NativeRightMessages, read_left: Callable[[], tuple[LLMMessageIR, ...]],
                 settled_series: NativeHistorySeries | None = None) -> None:
        object.__setattr__(self, "_preamble", preamble)
        object.__setattr__(self, "_batches", batches)
        object.__setattr__(self, "_right", right)
        object.__setattr__(self, "_read_left", read_left)
        object.__setattr__(self, "_left", None)
        object.__setattr__(self, "_settled_series", settled_series)
        leading = settled_series.leading_count(batches) if settled_series is not None else len(batches)
        object.__setattr__(self, "_series_offset", leading)
        count = sum(len(batch.message_ids) for batch in batches[:leading])
        if settled_series is not None:
            count += settled_series.message_count
        object.__setattr__(self, "_prefix_count", len(preamble) + count)

    @property
    def preamble(self) -> tuple[LLMMessageIR, ...]:
        return self._preamble

    @property
    def settled_series(self) -> NativeHistorySeries | None:
        return self._settled_series

    @property
    def series_offset(self) -> int:
        return self._series_offset

    @property
    def batches(self) -> tuple[NativeHistoryBatch, ...]:
        return self._batches

    def with_right(self, right: tuple[LLMMessageIR, ...] | NativeRightMessages) -> NativeProjectedMessages:
        view = NativeProjectedMessages(self._preamble, self._batches, right, self._read_left, self._settled_series)
        object.__setattr__(view, "_left", self._left)
        return view

    def prefix_with_suffix(self, count: int, suffix: tuple[LLMMessageIR, ...]) -> NativeProjectedMessages | tuple[LLMMessageIR, ...]:
        if not 0 <= count <= len(self):
            raise ValueError("native projected prefix exceeds source")
        preamble_count = len(self._preamble)
        if count < preamble_count:
            return (*self._preamble[:count], *suffix)
        if count >= self._prefix_count:
            limit = count - self._prefix_count
            right = (self._right.prefix_with_suffix(limit, suffix) if isinstance(self._right, NativeRightMessages)
                     else (*self._right[:limit], *suffix))
            return self.with_right(right)
        # Keep every complete L batch as its original pin. Only the single
        # boundary batch becomes a native sliced R; no settled-body read.
        remaining = count - preamble_count
        kept: list[NativeHistoryBatch] = []
        full = 0
        tail: tuple[LLMMessageIR, ...] | NativeRightMessages = suffix
        for batch in self._batches:
            extent = len(batch.message_ids)
            if remaining >= extent:
                kept.append(batch)
                full += extent
                remaining -= extent
                continue
            if remaining:
                composer = batch.compose_ranges
                if composer is None:
                    return (*self[:count], *suffix)
                first, stop = full, full + remaining
                selected = composer((NativeHistoryRange(batch, 0, remaining),),
                                    lambda: self._settled()[first:stop])
                tail = selected.with_tail(suffix)
            break
        return NativeProjectedMessages(self._preamble, tuple(kept), tail,
                                       lambda: self._settled()[:full] if full else ())

    @property
    def right(self) -> tuple[LLMMessageIR, ...] | NativeRightMessages:
        return self._right

    @property
    def materialized(self) -> bool:
        return self._left is not None

    def _settled(self) -> tuple[LLMMessageIR, ...]:
        if self._left is None:
            left = self._read_left()
            if tuple(m.message_id for m in left) != tuple(identity for batch in self._batches for identity in batch.message_ids):
                raise RuntimeError("native settled projection materialization changed")
            object.__setattr__(self, "_left", left)
            return left
        return self._left

    def message_ids(self) -> tuple[str, ...]:
        right_ids = self._right.message_ids() if isinstance(self._right, NativeRightMessages) else tuple(m.message_id for m in self._right)
        return (*tuple(m.message_id for m in self._preamble),
                *(identity for batch in self._batches for identity in batch.message_ids),
                *right_ids)

    def message_id_at(self, index: int) -> str:
        if not 0 <= index < len(self):
            raise IndexError(index)
        if index < len(self._preamble):
            return self._preamble[index].message_id
        if index >= self._prefix_count:
            offset = index - self._prefix_count
            return (self._right.message_id_at(offset) if isinstance(self._right, NativeRightMessages)
                    else self._right[offset].message_id)
        # Consult only immutable batch identity metadata, never read payloads.
        offset = index - len(self._preamble)
        for batch in self._batches:
            if offset < len(batch.message_ids):
                return batch.message_ids[offset]
            offset -= len(batch.message_ids)
        raise RuntimeError("native projected message identity extent changed")

    def __len__(self) -> int:
        return self._prefix_count + len(self._right)

    @overload
    def __getitem__(self, index: int) -> LLMMessageIR: ...
    @overload
    def __getitem__(self, index: slice) -> tuple[LLMMessageIR, ...]: ...
    def __getitem__(self, index: int | slice) -> LLMMessageIR | tuple[LLMMessageIR, ...]:
        if isinstance(index, slice):
            start, stop, step = index.indices(len(self))
            if step == 1:
                if stop <= start:
                    return ()
                if stop <= len(self._preamble):
                    return self._preamble[start:stop]
                if start >= self._prefix_count:
                    return self._right[start - self._prefix_count:stop - self._prefix_count]
            return (*self._preamble, *self._settled(), *self._right)[index]
        if index < 0:
            index += len(self)
        if not 0 <= index < len(self):
            raise IndexError(index)
        if index < len(self._preamble):
            return self._preamble[index]
        if index >= self._prefix_count:
            return self._right[index - self._prefix_count]
        return self._settled()[index - len(self._preamble)]

    def __iter__(self) -> Iterator[LLMMessageIR]:
        yield from self._preamble
        yield from self._settled()
        yield from self._right

    def __eq__(self, other: object) -> bool:
        if other is self:
            return True
        if isinstance(other, Sequence):
            return tuple(self) == tuple(other)
        return NotImplemented

    def __repr__(self) -> str:
        return f"NativeProjectedMessages(prefix={self._prefix_count}, right={len(self._right)})"


@dataclass(frozen=True, slots=True)
class NativeControlHistory:
    """Exact owner-proved historical control view and its cold reader."""
    batches: tuple[NativeHistoryBatch, ...]
    series: NativeHistorySeries | None
    read_left: Callable[[], tuple[LLMMessageIR, ...]] = field(repr=False, compare=False)
    handoff: bool
    unbound_opaque: bool = False


@dataclass(frozen=True, slots=True)
class NativeHistoryProjection:
    preamble_count: int
    batches: tuple[NativeHistoryBatch, ...]
    source_messages: tuple[LLMMessageIR, ...] | NativeProjectedMessages = field(compare=False, repr=False)
    frozen_preamble: NativeFrozenPreamble | None = field(default=None, compare=False, repr=False)
    _prefix_count: int = field(init=False, compare=False, repr=False)
    prefix_has_image: bool = field(init=False, compare=False, repr=False)
    prefix_has_native_window: bool = field(init=False, compare=False, repr=False)
    settled_series: NativeHistorySeries | None = field(init=False, compare=False, repr=False, default=None)
    series_offset: int = field(init=False, compare=False, repr=False, default=0)

    def __post_init__(self) -> None:
        if self.frozen_preamble is not None and (
                not isinstance(self.source_messages, NativeProjectedMessages)
                or self.source_messages.preamble is not self.frozen_preamble.messages):
            raise ValueError("native preamble does not own the projected instructions")
        if self.preamble_count < 0:
            raise ValueError("invalid native projection preamble")
        object.__setattr__(self, "batches", tuple(self.batches))
        if isinstance(self.source_messages, NativeProjectedMessages):
            source = self.source_messages
            if (self.preamble_count != len(source.preamble) or len(self.batches) != len(source.batches)
                    or (self.batches is not source.batches and any(a is not b for a, b in zip(self.batches, source.batches)))):
                raise ValueError("native projection does not own the selected message view")
            inspect = () if self.frozen_preamble is not None and self.frozen_preamble.plain_instruction else source.preamble
            if any(m.prompt_region != PromptRegionIR.STABLE_SYSTEM for m in inspect):
                raise ValueError("native projection preamble region")
            tail = source.right.tail if isinstance(source.right, NativeRightMessages) else source.right
            if any(m.prompt_region in {PromptRegionIR.STABLE_SYSTEM, PromptRegionIR.SETTLED_HISTORY} for m in tail):
                raise ValueError("native projection has uncovered stable prefix")
            if any(isinstance(part, ArtifactRefPartIR) for m in inspect for part in m.parts):
                raise ValueError("unresolved artifact in native projection preamble")
            series = source.settled_series
            offset = source.series_offset
            object.__setattr__(self, "settled_series", series)
            object.__setattr__(self, "series_offset", offset)
            facts = []
            for batch in self.batches[:offset]:
                if batch.facts is None:
                    raise ValueError("native selected projection lacks admission facts")
                facts.append(batch.facts)
            if series is not None:
                facts.append(series.facts)
            object.__setattr__(self, "_prefix_count", len(source) - len(source.right))
            object.__setattr__(self, "prefix_has_image", any(isinstance(part, ImagePartIR)
                for m in inspect for part in m.parts) or any(fact.has_image for fact in facts))
            object.__setattr__(self, "prefix_has_native_window", any(m.replay is not None and "_pal_compaction" in m.replay.payload
                for m in inspect) or any(fact.has_native_window for fact in facts))
            return
        object.__setattr__(self, "source_messages", tuple(self.source_messages))
        object.__setattr__(self, "series_offset", len(self.batches))
        count = self.preamble_count + sum(len(batch.message_ids) for batch in self.batches)
        if count > len(self.source_messages):
            raise ValueError("native projection exceeds source messages")
        # Establish the immutable recipe's extent once, rather than
        # rescanning stable IDs/regions at each budget or wire admission.
        if any(message.prompt_region != PromptRegionIR.STABLE_SYSTEM
                for message in self.source_messages[:self.preamble_count]):
            raise ValueError("native projection preamble region")
        settled = self.source_messages[self.preamble_count:count]
        if (any(message.prompt_region != PromptRegionIR.SETTLED_HISTORY for message in settled)
                or tuple(message.message_id for message in settled)
                != tuple(identity for batch in self.batches for identity in batch.message_ids)):
            raise ValueError("native projection batch identities changed")
        if count < len(self.source_messages) and self.source_messages[count].prompt_region in {
                PromptRegionIR.STABLE_SYSTEM, PromptRegionIR.SETTLED_HISTORY}:
            raise ValueError("native projection has uncovered stable prefix")
        if any(isinstance(part, ArtifactRefPartIR)
               for message in self.source_messages[:count] for part in message.parts):
            raise ValueError("unresolved artifact in native projection prefix")
        # ABI-v2 wheels without the optional fact receipt still have a
        # compatibility projection. Current native tokens supply the settled
        # flags without reading their message payloads again.
        preamble = self.source_messages[:self.preamble_count]
        image = any(isinstance(part, ImagePartIR) for message in preamble for part in message.parts)
        window = any(message.replay is not None and "_pal_compaction" in message.replay.payload for message in preamble)
        offset = self.preamble_count
        for batch in self.batches:
            end = offset + len(batch.message_ids)
            if batch.facts is not None:
                image |= batch.facts.has_image
                window |= batch.facts.has_native_window
            else:
                image |= any(isinstance(part, ImagePartIR) for message in self.source_messages[offset:end] for part in message.parts)
                window |= any(message.replay is not None and "_pal_compaction" in message.replay.payload
                              for message in self.source_messages[offset:end])
            offset = end
        object.__setattr__(self, "_prefix_count", count)
        object.__setattr__(self, "prefix_has_image", image)
        object.__setattr__(self, "prefix_has_native_window", window)

    @property
    def prefix_count(self) -> int:
        return self._prefix_count

    def right_messages(self) -> tuple[LLMMessageIR, ...] | NativeRightMessages:
        if isinstance(self.source_messages, NativeProjectedMessages):
            return self.source_messages.right
        return self.source_messages[self.prefix_count:]


@dataclass(frozen=True, slots=True, eq=False)
class NativeFailureContext:
    """Request-local immutable diagnostic R, read only on failure."""
    identity: Mapping[str, Any]
    read_right: Callable[[], list[dict[str, Any]]] = field(repr=False)

    def __post_init__(self) -> None:
        object.__setattr__(self, "identity", freeze_json_mapping(self.identity))

    def materialize(self) -> dict[str, Any]:
        return {**self.identity, "right_messages": self.read_right()}


@dataclass(frozen=True)
class LLMRequestIR:
    messages: tuple[LLMMessageIR, ...] | NativeProjectedMessages | NativeRightMessages
    tools: tuple[_ToolDefinitionIR, ...]
    policy: GenerationPolicyIR
    model_hint: str | None = None
    logical_scope_id: str = ""
    metadata: Mapping[str, Any] = field(default_factory=dict)
    request_instructions: str = ""
    # Owner-local projection provenance, excluded from canonical semantic
    # serialization/equality and never sent to a provider.
    native_history_projection: NativeHistoryProjection | None = field(default=None, compare=False, repr=False)
    native_tools: NativeFrozenTools | None = field(default=None, compare=False, repr=False)
    native_failure_context: NativeFailureContext | None = field(default=None, compare=False, repr=False)

    def __post_init__(self) -> None:
        if not (isinstance(self.messages, NativeRightMessages) or
                (isinstance(self.messages, NativeProjectedMessages) and self.native_history_projection is not None
                 and self.native_history_projection.source_messages is self.messages)):
            object.__setattr__(self, "messages", tuple(self.messages))
        object.__setattr__(self, "tools", tuple(self.tools))
        if self.native_tools is not None and self.native_tools.definitions is not self.tools:
            object.__setattr__(self, "native_tools", None)
        object.__setattr__(self, "logical_scope_id", str(self.logical_scope_id or "").strip())
        object.__setattr__(self, "metadata", freeze_json_mapping(self.metadata))
        recipe = self.native_history_projection
        unchecked = recipe.right_messages() if (
            recipe is not None and recipe.source_messages is self.messages
        ) else self.messages
        if isinstance(unchecked, NativeRightMessages):
            unchecked = unchecked.tail
        if any(
            isinstance(part, ArtifactRefPartIR)
            for message in unchecked
            # Sealed assistant response/preview parts cannot contain an
            # ArtifactRef. The native message seal checks the role contract.
            if not isinstance(message.parts, (NativeTerminalParts, NativePreviewParts))
            for part in message.parts
        ):
            raise ValueError("unresolved artifact reference reached LLM request boundary")

    def message_ids(self) -> tuple[str, ...]:
        if isinstance(self.messages, (NativeProjectedMessages, NativeRightMessages)):
            return self.messages.message_ids()
        return tuple(message.message_id for message in self.messages)

    def message_id_at(self, index: int) -> str:
        if not 0 <= index < len(self.messages):
            raise IndexError(index)
        if isinstance(self.messages, (NativeProjectedMessages, NativeRightMessages)):
            return self.messages.message_id_at(index)
        return self.messages[index].message_id

    def with_message_suffix(self, suffix: tuple[LLMMessageIR, ...], *, keep: int | None = None) -> LLMRequestIR:
        """Keep an exact leading extent and append external messages after it."""
        source = self.messages
        count = len(source) if keep is None else keep
        if not 0 <= count <= len(source):
            raise ValueError("request prefix exceeds source messages")
        if count == len(source) and not suffix:
            return self
        recipe = self.native_history_projection
        messages: NativeProjectedMessages | NativeRightMessages | tuple[LLMMessageIR, ...]
        if (isinstance(source, NativeProjectedMessages) and recipe is not None and recipe.source_messages is source
                and (count >= recipe.prefix_count or any(batch.compose_ranges is not None for batch in source.batches))):
            messages = source.prefix_with_suffix(count, suffix)
            if isinstance(messages, NativeProjectedMessages):
                frozen = recipe.frozen_preamble if recipe is not None and recipe.source_messages is source else None
                projection = NativeHistoryProjection(len(messages.preamble), messages.batches, messages, frozen)
                return replace(self, messages=messages, native_history_projection=projection)
            return replace(self, messages=messages, native_history_projection=None)
        if recipe is not None and recipe.source_messages is source and count >= recipe.prefix_count:
            messages = (*source[:count], *suffix)
            return replace(self, messages=messages, native_history_projection=replace(recipe, source_messages=messages))
        messages = (source.prefix_with_suffix(count, suffix) if isinstance(source, NativeRightMessages)
                    else (*source[:count], *suffix))
        return replace(self, messages=messages, native_history_projection=None)

    def conversation_message_ids(self) -> tuple[str, ...]:
        """Anchor coverage excludes system and developer messages at every position."""
        def authored_ids(messages: Sequence[LLMMessageIR]) -> tuple[str, ...]:
            return tuple(m.message_id for m in messages if m.role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER})

        messages = self.messages
        ids: list[str] = []
        if isinstance(messages, NativeProjectedMessages):
            ids.extend(authored_ids(messages.preamble))
            for batch in messages.batches:
                if batch.read_conversation_ids is None:
                    return authored_ids(messages)
                ids.extend(batch.read_conversation_ids(batch.handle))
            messages = messages.right
        if isinstance(messages, NativeRightMessages) and messages.batch.read_conversation_ids is not None:
            ids.extend(messages.batch.read_conversation_ids(messages.batch.handle))
            messages = messages.tail
        ids.extend(authored_ids(messages))
        return tuple(ids)


def request_has_image_input(request: LLMRequestIR) -> bool:
    recipe = request.native_history_projection
    if recipe is not None and recipe.source_messages is request.messages:
        if recipe.prefix_has_image:
            return True
        messages = recipe.right_messages()
    else:
        messages = request.messages
    if isinstance(messages, NativeRightMessages):
        facts = messages.batch.facts
        if facts and facts.has_image:
            return True
        messages = messages.tail
    for message in messages:
        parts = message.parts
        if isinstance(parts, NativeTerminalParts):
            image = parts.receipt.pin.response_has_image()
            if image is not None:
                if image:
                    return True
                continue
        elif isinstance(parts, NativePreviewParts):
            # Native assistant delta vocabulary has no image alternative.
            continue
        if any(isinstance(part, ImagePartIR) for part in parts):
            return True
    return False


@dataclass(frozen=True)
class LLMUsageIR:
    input_tokens: int = 0
    uncached_input_tokens: int = 0
    cached_input_tokens: int = 0
    cache_write_input_tokens: int = 0
    output_tokens: int = 0
    reasoning_tokens: int = 0
    reasoning_tokens_reported: bool = False
    cost: float = 0.0
    reported: bool = False
    usage_anomaly: str = ""
    reported_fields: tuple[str, ...] = ()
    raw_counters: tuple[tuple[str, int | float], ...] = ()
    raw_input_tokens: int | None = None
    input_accounting: str = "unknown"
    final: bool = False

    def __post_init__(self) -> None:
        object.__setattr__(self, "reported_fields", tuple(self.reported_fields))
        object.__setattr__(self, "raw_counters", tuple(tuple(item) for item in self.raw_counters))

    def has(self, field_name: str) -> bool:
        # Old serialized IR did not retain zero/missing distinctions. A
        # nonzero counter is evidence; a legacy zero must remain unknown.
        return field_name in self.reported_fields or bool(
            self.reported and self.input_accounting == "unknown" and not self.reported_fields and getattr(self, field_name, 0)
        )

    @property
    def cost_reported(self) -> bool:
        return self.has("cost")

    @property
    def cache_partition_reported(self) -> bool:
        return all(self.has(name) for name in (
            "input_tokens", "cached_input_tokens", "cache_write_input_tokens"
        ))


@dataclass(frozen=True)
class LLMResponseIR:
    message: LLMMessageIR
    finish_reason: LLMFinishReason
    usage: LLMUsageIR = field(default_factory=LLMUsageIR)
    provider_response_count: int = 1
    provider_generation_id: str = ""
    returned_model: str = ""
    actual_provider: str = ""
    service_tier: str = ""
    attempt_ids: tuple[str, ...] = ()
    reasoning_context: str = ""
    # Ephemeral native logical generation authority; never serialized or
    # installed into the durable conversation message.
    native_recovery_binding: NativeRecoveryBindingPin | None = field(default=None, repr=False, compare=False)
    native_generation_terminal: NativeRecoveryBindingPin | None = field(default=None, repr=False, compare=False)

    def __post_init__(self) -> None:
        object.__setattr__(
            self,
            "finish_reason",
            LLMFinishReason(self.finish_reason),
        )
        object.__setattr__(self, "attempt_ids", tuple(self.attempt_ids))
        if self.message.role != MessageRole.ASSISTANT:
            raise ValueError("LLM response message must have the assistant role")

    @property
    def text(self) -> str:
        return self.message.text

    @property
    def reasoning_text(self) -> str:
        return self.message.reasoning_text

    @property
    def tool_calls(self) -> tuple[_ToolCallIR, ...]:
        return self.message.tool_calls


@dataclass(frozen=True, slots=True, eq=False)
class NativeAssistantDelta:
    """One exact native observation of a cumulative compatibility preview."""

    pin: NativeIRPin
    sequence: int
    source: LLMMessageIR = field(repr=False)

    def __post_init__(self) -> None:
        if self.pin.kind is not NativeIRPinKind.ASSISTANT_DELTA or self.sequence <= 0:
            raise ValueError("invalid native assistant delta receipt")


@dataclass(frozen=True)
class LLMResponseUpdate:
    # A terminal update owns request-local execution facts.
    response: LLMResponseIR
    delta_kind: LLMResponseDeltaKind
    text_delta: str = ""
    tool_call: _ToolCallIR | None = None
    item_id: str = ""
    item_kind: LLMResponseItemKind | None = None
    completion: LLMGenerationResult | None = None
    native_delta: NativeAssistantDelta | None = field(default=None, compare=False, repr=False)

    def __post_init__(self) -> None:
        if self.native_delta is not None and self.native_delta.source is not self.response.message:
            object.__setattr__(self, "native_delta", None)
        object.__setattr__(
            self,
            "delta_kind",
            LLMResponseDeltaKind(self.delta_kind),
        )
        if self.item_kind is not None:
            object.__setattr__(
                self,
                "item_kind",
                LLMResponseItemKind(self.item_kind),
            )
        if self.delta_kind == LLMResponseDeltaKind.ITEM_COMMITTED:
            if not str(self.item_id or "").strip():
                raise ValueError("committed LLM item must have a stable item_id")
            if self.item_kind is None:
                raise ValueError("committed LLM item must declare item_kind")
            if (
                self.item_kind == LLMResponseItemKind.TOOL_CALL
                and self.tool_call is None
            ):
                raise ValueError("committed LLM tool item must carry its tool call")
