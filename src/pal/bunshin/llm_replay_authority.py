"""Read replay proof only from the exact Manager-selected restart safe point."""
from __future__ import annotations

import hashlib
import json
from collections.abc import Mapping
from pathlib import Path
from typing import Any

from pal.bunshin.checkpoint import AgentSessionCheckpointError, open_agent_session_checkpoint
from pal.bunshin.llm_proxy import LLMProxyError
from pal.llm.ir import LLMMessageIR, MessageRole
from pal.llm.serde import message_from_payload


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
        rows = payload["l1_turns"]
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
    except (OSError, KeyError, TypeError, ValueError, RecursionError, AgentSessionCheckpointError):
        raise LLMProxyError("Manager-selected semantic checkpoint replay could not be proved", kind="local_state") from None
