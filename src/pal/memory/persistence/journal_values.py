"""Legacy payload indexing and portable typed delta operations."""
from __future__ import annotations
from copy import deepcopy
from typing import Any
from pal.memory.persistence.checkpoint import ResidentCheckpointError
from pal.memory.persistence.contracts import validate_runtime_snapshot

def _indexed(snapshot: dict) -> dict:
    value = deepcopy(snapshot)
    value.pop("sequence", None)
    memory = value["modules"].get("memory")
    if memory is not None:
        payload = memory["payload"]
        turns = payload.pop("l1_turns")
        payload["turn_order"] = [turn["turn_id"] for turn in turns]
        payload["turn_records"] = {}
        for turn in turns:
            messages = turn.pop("messages")
            turn["message_order"] = [message["message_id"] for message in messages]
            turn["message_records"] = {message["message_id"]: message for message in messages}
            payload["turn_records"][turn["turn_id"]] = turn
    return value


def _snapshot(indexed: dict, sequence: int) -> dict:
    value = deepcopy(indexed)
    value["sequence"] = sequence
    memory = value["modules"].get("memory")
    if memory is not None:
        payload = memory["payload"]
        records = payload.pop("turn_records")
        order = payload.pop("turn_order")
        if len(order) != len(set(order)) or set(order) != set(records):
            raise ResidentCheckpointError("journal turn order is invalid")
        turns = []
        for key in order:
            turn = records[key]
            messages = turn.pop("message_records")
            message_order = turn.pop("message_order")
            if len(message_order) != len(set(message_order)) or set(message_order) != set(messages):
                raise ResidentCheckpointError("journal message order is invalid")
            turn["messages"] = [messages[message_id] for message_id in message_order]
            turns.append(turn)
        payload["l1_turns"] = turns
    return validate_runtime_snapshot(value)


def _changes(old: Any, new: Any, path: tuple[str, ...] = ()) -> list[dict]:
    if old == new:
        return []
    if isinstance(old, dict) and isinstance(new, dict):
        result = [{"op": "delete", "path": [*path, key]} for key in sorted(old.keys() - new.keys())]
        for key in sorted(new):
            if key not in old:
                result.append({"op": "set", "path": [*path, key], "value": new[key]})
            else:
                result.extend(_changes(old[key], new[key], (*path, key)))
        return result
    if isinstance(old, list) and isinstance(new, list) and new[:len(old)] == old:
        return [{"op": "append", "path": list(path), "value": new[len(old):]}]
    return [{"op": "set", "path": list(path), "value": new}]


def _apply(value: dict, operations: list) -> None:
    for operation in operations:
        if not isinstance(operation, dict):
            raise ResidentCheckpointError("invalid journal operation")
        path = operation.get("path")
        kind = operation.get("op")
        fields = {"op", "path"} if kind == "delete" else {"op", "path", "value"}
        if (set(operation) != fields or kind not in {"set", "delete", "append"}
                or not isinstance(path, list) or not path or any(not isinstance(key, str) for key in path)):
            raise ResidentCheckpointError("invalid journal operation")
        parent = value
        for key in path[:-1]:
            parent = parent[key]
            if not isinstance(parent, dict):
                raise ResidentCheckpointError("invalid journal path")
        key = path[-1]
        if kind == "delete":
            del parent[key]
        elif kind == "append":
            if not isinstance(parent[key], list) or not isinstance(operation["value"], list):
                raise ResidentCheckpointError("invalid journal append")
            parent[key].extend(operation["value"])
        else:
            parent[key] = operation["value"]

