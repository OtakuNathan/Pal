"""Read replay proof only from the exact Manager-selected restart safe point."""
from __future__ import annotations

import hashlib
import json
from collections.abc import Mapping
from pathlib import Path
from typing import Any, Protocol, cast

from pal.bunshin.checkpoint import AgentSessionCheckpointError, open_agent_session_checkpoint
from tests.legacy_host.role.llm_proxy import LLMProxyError
from pal.bunshin.paths import role_session_attempt_directory
from pal.foundation.native_contracts import bind_native_factory
from pal.llm.ir import LLMMessageIR, MessageRole
from pal.llm.serde import message_from_payload


_NATIVE_FILE_READ_STAGE = 5  # role_checkpoint_file::Stage::read


def selected_checkpoint_replays(runtime_root: Path, session_id: str,
                                pack_metadata: Mapping[str, Any]) -> tuple[LLMMessageIR, ...]:
    binding = pack_metadata.get("agent_session")
    if binding is None:
        return ()
    if not isinstance(binding, Mapping) or binding.get("session_id") != session_id:
        raise LLMProxyError("semantic checkpoint session binding refused", kind="local_state")
    path = binding.get("continuation_input_path")
    digest = binding.get("continuation_input_sha256")
    if not path and not digest:
        # New role: there is no restart authority to restore.
        return ()
    if not isinstance(path, str) or not isinstance(digest, str) or len(digest) != 64:
        raise LLMProxyError("semantic checkpoint input has no exact Manager digest", kind="local_state")
    try:
        raw = Path(path).read_bytes()
        if hashlib.sha256(raw).hexdigest() != digest:
            raise ValueError("selected checkpoint changed")
        envelope = json.loads(raw)
        value = open_agent_session_checkpoint(runtime_root, envelope, read_only=True)
        if (value.get("logical_coroutine_id") != session_id or value.get("workflow_id") != binding.get("workflow_id")
                or value.get("stage_key") != binding.get("stage_key")
                or type(binding.get("fencing_token")) is not int or binding["fencing_token"] <= 0):
            raise ValueError("selected checkpoint identity changed")
        payload = value["runtime_snapshot"]["modules"]["memory"]["payload"]
        return _replay_messages(payload["l1_turns"])
    except (OSError, KeyError, TypeError, ValueError, RecursionError, AgentSessionCheckpointError):
        raise LLMProxyError("Manager-selected semantic checkpoint replay could not be proved", kind="local_state") from None



def _replay_messages(rows: Any) -> tuple[LLMMessageIR, ...]:
    if not isinstance(rows, list):
        raise ValueError("selected history is not inline L1")
    messages = []
    for turn in rows:
        if not isinstance(turn["messages"], list):
            raise ValueError("invalid selected L1 turn")
        for row in turn["messages"]:
            message = message_from_payload(row)
            if message.replay is not None:
                if message.role is not MessageRole.ASSISTANT:
                    raise ValueError("selected replay role refused")
                messages.append(message)
    return tuple(messages)


class CheckpointReplaySource(Protocol):
    def __call__(self, runtime_root: Path, session_id: str, pack_metadata: Mapping[str, Any], *,
                 attempt_id: str) -> tuple[LLMMessageIR, ...]: ...


def portable_checkpoint_replays(runtime_root: Path, session_id: str, pack_metadata: Mapping[str, Any], *,
                                attempt_id: str) -> tuple[LLMMessageIR, ...]:
    return selected_checkpoint_replays(runtime_root, session_id, pack_metadata)


class _Owner(Protocol):
    def observe(self, value: tuple[str, str, str, str, str, str, int]) -> tuple[int, int, int, int, int, str]: ...


class _Module(Protocol):
    ROLE_CHECKPOINT_REPLAY_ENABLED: int
    def RoleCheckpointReplay(self, version: int) -> _Owner: ...


class NativeCheckpointReplayObserver:
    """Physical read/identity/auth/L1 projection, selected once by the Manager."""

    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(lambda: ((native.ROLE_CHECKPOINT_REPLAY_ENABLED,), native.RoleCheckpointReplay),
                                      (1,), "native Manager checkpoint replay contract unavailable")
        self._owner = factory(1)

    def __call__(self, runtime_root: Path, session_id: str, pack_metadata: Mapping[str, Any], *,
                 attempt_id: str) -> tuple[LLMMessageIR, ...]:
        binding = pack_metadata.get("agent_session")
        if binding is None:
            return ()
        if not isinstance(binding, Mapping) or binding.get("session_id") != session_id:
            raise LLMProxyError("semantic checkpoint session binding refused", kind="local_state")
        path = binding.get("continuation_input_path")
        digest = binding.get("continuation_input_sha256")
        if not path and not digest:
            return ()
        if not isinstance(path, str) or not isinstance(digest, str) or len(digest) != 64:
            raise LLMProxyError("semantic checkpoint input has no exact Manager digest", kind="local_state")
        workflow, stage, fence = binding.get("workflow_id"), binding.get("stage_key"), binding.get("fencing_token")
        try:
            attempt_directory = role_session_attempt_directory(runtime_root, session_id, attempt_id)
            if (not isinstance(workflow, str) or not isinstance(stage, str) or type(fence) is not int or not 0 < fence < 2**64
                    or not attempt_id or Path(path) != attempt_directory / "continuation-input.json"):
                raise ValueError("selected checkpoint binding refused")
            code, file_code, read_stage, system, auth_code, turns = self._owner.observe(
                (str(runtime_root), session_id, attempt_directory.name, digest, workflow, stage, fence))
            if code != 0:
                raise LLMProxyError(
                    f"Manager-selected semantic checkpoint replay could not be proved "
                    f"(native={code}, file={file_code}, stage={read_stage}, system={system}, auth={auth_code})",
                    kind="local_state",
                )
            if file_code or read_stage != _NATIVE_FILE_READ_STAGE or system or auth_code or not turns:
                raise ValueError("native checkpoint replay observation receipt mismatch")
            return _replay_messages(json.loads(turns))
        except (OSError, KeyError, TypeError, ValueError, RecursionError, AgentSessionCheckpointError):
            raise LLMProxyError("Manager-selected semantic checkpoint replay could not be proved", kind="local_state") from None
