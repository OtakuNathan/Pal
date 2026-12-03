from __future__ import annotations

import hashlib
import json
from abc import ABC, abstractmethod
from dataclasses import dataclass, field, replace
from enum import IntEnum
from typing import TYPE_CHECKING, Any, Callable, Protocol, cast

from pal.shared import GuardAction, GuardStatus
from pal.foundation.native_ir_pin import NativeIRPin, NativeIRPinKind

if TYPE_CHECKING:
    from pal.core.runtime_config import RuntimeConfig


NOISY_RESULT_KEYS = frozenset(
    {
        "created_at",
        "updated_at",
        "timestamp",
        "trace_id",
        "request_id",
        "event_id",
    }
)


def _stable_serialize(value: Any) -> str:
    return json.dumps(value, ensure_ascii=True, separators=(",", ":"), sort_keys=True)


def _normalize_result(value: Any) -> Any:
    if isinstance(value, dict):
        return {
            key: _normalize_result(item)
            for key, item in sorted(value.items())
            if key not in NOISY_RESULT_KEYS
        }
    if isinstance(value, list):
        return [_normalize_result(item) for item in value]
    return value


def canonical_tool_signature_hash(
    tool_name: str,
    args: dict[str, Any],
    *,
    provider_id: str | None = None,
) -> str:
    # Guard decisions must be based on effect identity, not prompt text. This
    # hash is the runtime's canonical "what action was attempted" key.
    payload = {
        "tool_name": tool_name,
        "args": args,
        "provider_id": provider_id or "",
    }
    return hashlib.sha256(_stable_serialize(payload).encode("utf-8")).hexdigest()


def canonical_result_fingerprint(result: Any) -> str:
    normalized = _normalize_result(result)
    return hashlib.sha256(_stable_serialize(normalized).encode("utf-8")).hexdigest()


@dataclass(frozen=True)
class ToolExecutionRecord:
    turn_id: str
    sequence: int
    tool_signature_hash: str
    result_fingerprint: str
    state_delta_hint: str = ""


@dataclass(frozen=True)
class ToolStagnationVerdict:
    status: str
    reason: str = ""
    matched_window: tuple[str, ...] = ()
    recommended_action: str = GuardAction.CONTINUE
    last_repeated: bool = False


@dataclass
class ToolStagnationGuardProcess:
    repeat_threshold: int = 0
    oscillation_window: int = 0
    history_by_turn: dict[str, list[ToolExecutionRecord]] = field(default_factory=dict)

    def __post_init__(self) -> None:
        if self.repeat_threshold <= 0:
            self.repeat_threshold = 3
        if self.oscillation_window <= 0:
            self.oscillation_window = 4

    @classmethod
    def from_config(cls, config: RuntimeConfig | None = None, **kwargs) -> ToolStagnationGuardProcess:
        if config is not None:
            kwargs.setdefault("repeat_threshold", config.stagnation_repeat_threshold)
            kwargs.setdefault("oscillation_window", config.stagnation_oscillation_window)
        return cls(**kwargs)

    def observe_batch(
        self,
        turn_id: str,
        records: list[ToolExecutionRecord],
    ) -> ToolStagnationVerdict:
        # The guard is intentionally standalone so stagnation policy can evolve
        # without rewriting turn orchestration.
        if not records:
            return ToolStagnationVerdict(status=GuardStatus.OK, last_repeated=self.last_result_repeated(turn_id))
        history = self.history_by_turn.setdefault(turn_id, [])
        history.extend(records)
        last_repeated = self.last_result_repeated(turn_id)
        repeat_verdict = self._repeat_stagnation(history)
        if repeat_verdict is not None:
            return replace(repeat_verdict, last_repeated=last_repeated)
        oscillation_verdict = self._oscillation_stagnation(history)
        if oscillation_verdict is not None:
            return replace(oscillation_verdict, last_repeated=last_repeated)
        return ToolStagnationVerdict(status=GuardStatus.OK, last_repeated=last_repeated)

    def last_result_repeated(self, turn_id: str) -> bool:
        """Observe an unchanged consecutive result without changing stop policy."""
        history = self.history_by_turn.get(turn_id, ())
        if len(history) < 2:
            return False
        previous, current = history[-2:]
        return (previous.tool_signature_hash == current.tool_signature_hash
                and previous.result_fingerprint == current.result_fingerprint)

    def clear(self, turn_id: str) -> None:
        self.history_by_turn.pop(turn_id, None)

    def _repeat_stagnation(self, history: list[ToolExecutionRecord]) -> ToolStagnationVerdict | None:
        if len(history) < self.repeat_threshold:
            return None
        window = history[-self.repeat_threshold :]
        signature = window[0].tool_signature_hash
        fingerprint = window[0].result_fingerprint
        if all(
            item.tool_signature_hash == signature and item.result_fingerprint == fingerprint
            for item in window
        ):
            return ToolStagnationVerdict(
                status="repeat_stagnation",
                reason="identical tool signature and result repeated",
                matched_window=tuple(item.tool_signature_hash for item in window),
                recommended_action=GuardAction.TERMINATE_TOOL_LOOP,
            )
        return None

    def _oscillation_stagnation(self, history: list[ToolExecutionRecord]) -> ToolStagnationVerdict | None:
        if len(history) < self.oscillation_window:
            return None
        window = history[-self.oscillation_window :]
        signatures = [item.tool_signature_hash for item in window]
        fingerprints = {item.result_fingerprint for item in window}
        if len(set(signatures)) == 2 and signatures[0] == signatures[2] and signatures[1] == signatures[3] and len(fingerprints) <= 2:
            return ToolStagnationVerdict(
                status="oscillation_stagnation",
                reason="tool loop oscillates between conflicting signatures",
                matched_window=tuple(signatures),
                recommended_action=GuardAction.TERMINATE_TOOL_LOOP,
            )
        return None


# Only open authored JSON fields are serialized by the Python facade. The
# native guard writes the exact surrounding canonical scalars into SHA-256.
AuthoredSignature = tuple[str, str, str]  # name, provider, canonical args
AuthoredResult = str | tuple[bool, str, str]  # whole extension bytes or ok, structured, text
AuthoredWire = tuple[str, str, str, str, AuthoredResult]
AcceptedWire = tuple[str, object, int, str, str, AuthoredResult]
NativeVerdictWire = tuple[int, bool, tuple[str, ...]]
_RESULT_FIELDS = frozenset({"ok", "structured", "text"})


def authored_tool_signature(tool_name: str, args: dict[str, Any], *, provider_id: str | None = None) -> AuthoredSignature:
    return tool_name, provider_id or "", "{}" if type(args) is dict and not args else _stable_serialize(args)


def _authored_result(payload: Any) -> AuthoredResult:
    # The ordinary execution result has a fixed top-level contract. Keep
    # Python's exact open-value normalization (including tuple/list and
    # number spelling) without encoding the possibly large fixed text.
    if (type(payload) is dict and payload.keys() == _RESULT_FIELDS
            and type(payload["ok"]) is bool and isinstance(payload["text"], str)):
        structured = payload["structured"]
        structured_bytes = ("null" if structured is None else "{}" if type(structured) is dict and not structured
                            else _stable_serialize(_normalize_result(structured)))
        return payload["ok"], structured_bytes, payload["text"]
    # An extension owns its arbitrary payload shape; hash its exact authored
    # canonical bytes on the same native guard, not a guessed default shape.
    return _stable_serialize(_normalize_result(payload))


class StagnationDigestCode(IntEnum):
    OK = 0
    INVALID_TEXT = 1
    INVALID_CANONICAL = 2
    UNAVAILABLE = 3
    INVALID_LOCATOR = 4


class NativeStagnationDigestError(RuntimeError):
    def __init__(self, code: StagnationDigestCode) -> None:
        super().__init__(f"native stagnation digest refused: {code.name.lower()}")
        self.code = code


class AuthoredStagnationGuard(ABC):
    @property
    @abstractmethod
    def authored_enabled(self) -> bool: ...

    @abstractmethod
    def observe_authored(self, turn_id: str, signature: AuthoredSignature, payload: Any) -> NativeVerdictWire: ...

    @property
    @abstractmethod
    def accepted_enabled(self) -> bool: ...

    @abstractmethod
    def observe_accepted(self, turn_id: str, pin: NativeIRPin, part_index: int,
                         call_id: str, payload: Any) -> NativeVerdictWire: ...


class NativeGuardBinding(Protocol):
    def valid(self) -> bool: ...
    def observe(self, observation: tuple[str, tuple[tuple[str, str], ...]]) -> NativeVerdictWire: ...
    def observe_authored(self, observation: AuthoredWire) -> tuple[int, NativeVerdictWire]: ...
    def observe_accepted(self, observation: AcceptedWire) -> tuple[int, NativeVerdictWire]: ...
    def repeated(self, turn: str) -> bool: ...
    def clear(self, turn: str) -> None: ...


class NativeGuardModule(Protocol):
    TURN_STAGNATION_ENABLED: int
    TURN_STAGNATION_AUTHORED_ENABLED: int
    TURN_STAGNATION_ACCEPTED_ENABLED: int
    TurnStagnation: Callable[[int, int], NativeGuardBinding]


class ToolStagnationGuard(Protocol):
    def observe_batch(self, turn_id: str, records: list[ToolExecutionRecord]) -> ToolStagnationVerdict: ...
    def last_result_repeated(self, turn_id: str) -> bool: ...
    def clear(self, turn_id: str) -> None: ...


class NativeToolStagnationGuard(AuthoredStagnationGuard):
    """Native owns the canonical digest stream and bounded observation window."""
    def __init__(self, module: object, config: RuntimeConfig) -> None:
        native = cast(NativeGuardModule, module)
        try:
            enabled = native.TURN_STAGNATION_ENABLED
        except AttributeError as exc:
            raise RuntimeError("native turn stagnation contract unavailable") from exc
        if enabled != 1:
            raise RuntimeError("native turn stagnation contract unavailable")
        try:
            self._authored_enabled = native.TURN_STAGNATION_AUTHORED_ENABLED == 1
        except AttributeError:
            self._authored_enabled = False  # earlier installed native image
        try:
            self._accepted_enabled = native.TURN_STAGNATION_ACCEPTED_ENABLED == 1
        except AttributeError:
            self._accepted_enabled = False  # earlier installed native image
        repeat = config.stagnation_repeat_threshold
        oscillation = config.stagnation_oscillation_window
        self._native = native.TurnStagnation(repeat if repeat > 0 else 3, oscillation if oscillation > 0 else 4)
        if not self._native.valid():
            raise ValueError("native stagnation policy requires repeat >= 1 and oscillation >= 1")

    @property
    def authored_enabled(self) -> bool:
        return self._authored_enabled

    def observe_authored(self, turn_id: str, signature: AuthoredSignature, payload: Any) -> NativeVerdictWire:
        if not self._authored_enabled:
            raise RuntimeError("native authored stagnation contract unavailable")
        name, provider, args = signature
        code, verdict = self._native.observe_authored((turn_id, name, provider, args, _authored_result(payload)))
        if code != 0:
            # Digest refusal never advances the native observation window, and
            # cannot be retried via a second digest/observation path.
            raise NativeStagnationDigestError(StagnationDigestCode(code))
        return verdict

    @property
    def accepted_enabled(self) -> bool:
        return self._accepted_enabled

    def observe_accepted(self, turn_id: str, pin: NativeIRPin, part_index: int,
                         call_id: str, payload: Any) -> NativeVerdictWire:
        if not self._accepted_enabled:
            raise RuntimeError("native accepted stagnation contract unavailable")
        if pin.kind is not NativeIRPinKind.RESPONSE:
            raise NativeStagnationDigestError(StagnationDigestCode.INVALID_LOCATOR)
        code, verdict = self._native.observe_accepted((turn_id, pin.handle, part_index, call_id, "", _authored_result(payload)))
        if code != 0:
            raise NativeStagnationDigestError(StagnationDigestCode(code))
        return verdict

    def observe_batch(self, turn_id: str, records: list[ToolExecutionRecord]) -> ToolStagnationVerdict:
        return decode_native_stagnation_verdict(self._native.observe((turn_id, tuple(
            (record.tool_signature_hash, record.result_fingerprint) for record in records))))

    def last_result_repeated(self, turn_id: str) -> bool:
        return self._native.repeated(turn_id)

    def clear(self, turn_id: str) -> None:
        self._native.clear(turn_id)


def decode_native_stagnation_verdict(value: NativeVerdictWire) -> ToolStagnationVerdict:
    kind, repeated, matched = value
    if kind == 0:
        return ToolStagnationVerdict(status=GuardStatus.OK, last_repeated=repeated)
    if kind == 1:
        return ToolStagnationVerdict(
            status="repeat_stagnation", reason="identical tool signature and result repeated",
            matched_window=matched, recommended_action=GuardAction.TERMINATE_TOOL_LOOP, last_repeated=repeated)
    if kind == 2:
        return ToolStagnationVerdict(
            status="oscillation_stagnation", reason="tool loop oscillates between conflicting signatures",
            matched_window=matched, recommended_action=GuardAction.TERMINATE_TOOL_LOOP, last_repeated=repeated)
    if kind == 3:
        # The reference indexes the first four positions on a candidate
        # match even with a shorter configured window. Preserve the
        # boundary failure without native out-of-range access.
        raise IndexError("list index out of range")
    raise RuntimeError(f"native stagnation observation refused: {kind}")
