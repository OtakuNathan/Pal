"""Canonical replay proof value conversion, independent of request execution."""
from __future__ import annotations

from collections.abc import Callable
import hashlib
import json
from enum import IntEnum
from typing import Any, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.llm.compaction import NATIVE_WINDOW_KEY, validate_native_window
from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, ReplayEnvelope
from pal.llm.serde import part_to_payload
from pal.shared.json_values import thaw_json


class _Code(IntEnum):
    OK = 0
    INVALID = 1
    CRYPTO = 2
    CONVERSION = 3


class _Module(Protocol):
    ROLE_REPLAY_PROOF_ENABLED: int
    def compile_role_replay_proof(self, value: tuple[bool, dict[str, Any]]) -> tuple[int, str]: ...


def compact_replay_value(replay: ReplayEnvelope) -> dict[str, Any]:
    return {"wire_shape": replay.wire_shape.value, "endpoint_id": replay.endpoint_id,
            "model_id": replay.model_id, "payload": thaw_json(replay.payload),
            "source_payload": thaw_json(replay.source_payload) if replay.source_payload is not None else None}


def _portable_digest(compact: bool, value: dict[str, Any]) -> str:
    digest = hashlib.sha256(json.dumps(value, sort_keys=True, ensure_ascii=False,
        allow_nan=False, separators=(",", ":")).encode()).hexdigest()
    return ("compact:" if compact else "") + digest


class ReplayProofCodec:
    def __init__(self, digest: Callable[[bool, dict[str, Any]], str]) -> None:
        self._digest = digest

    @classmethod
    def portable(cls) -> ReplayProofCodec:
        return cls(_portable_digest)

    @classmethod
    def native(cls, module: object) -> ReplayProofCodec:
        native = cast(_Module, module)
        compile_proof = bind_native_factory(lambda: ((native.ROLE_REPLAY_PROOF_ENABLED,), native.compile_role_replay_proof),
                                            (1,), "native Manager replay proof codec unavailable")

        def digest(compact: bool, value: dict[str, Any]) -> str:
            raw, result = compile_proof((compact, value))
            code = _Code(raw)
            if code is not _Code.OK:
                raise ValueError(f"native Manager replay proof refused: {code.name.lower()}")
            prefix = "compact:" if compact else ""
            suffix = result[len(prefix):]
            if not result.startswith(prefix) or len(suffix) != 64 or any(ch not in "0123456789abcdef" for ch in suffix):
                raise ValueError("native Manager replay proof receipt mismatch")
            return result

        return cls(digest)

    def ordinary(self, message: LLMMessageIR) -> str | None:
        if message.replay is None:
            return None
        # Do not materialize local metadata, prompt-region or diagnostic
        # satellites that are deliberately excluded from this proof.
        value = {"message_id": message.message_id, "role": message.role.value, "state": message.state.value,
                 "parts": [part_to_payload(item) for item in message.parts],
                 "replay": compact_replay_value(message.replay)}
        return self._digest(False, value)

    def compact(self, replay: ReplayEnvelope) -> str:
        validate_native_window(replay)
        return self._digest(True, compact_replay_value(replay))

    def message(self, message: LLMMessageIR) -> str | None:
        replay = message.replay
        if (replay is not None and NATIVE_WINDOW_KEY in replay.payload and message.role is MessageRole.ASSISTANT
                and message.state is MessageState.COMPLETE and not message.parts
                and message.semantic_kind in {"conversation_continuity", "runtime_context_summary"}):
            # Memory assigns a new message ID when this verified opaque
            # compact window becomes a new continuity seed.
            return self.compact(replay)
        return self.ordinary(message)
