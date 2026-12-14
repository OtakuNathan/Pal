"""Typed journal receipt and MessagePack value boundary."""
from __future__ import annotations
from copy import deepcopy
from enum import IntEnum
from typing import Any, Callable
import math
import msgpack  # type: ignore[import-untyped]  # Bound and checked at the wire boundary.
from pal.memory.persistence.checkpoint import ResidentCheckpointError
from pal.memory.persistence.contracts import NativeHistoryCapture, NativeResetArchiveCapture

MAX_RECORD = 256 * 1024 * 1024
MAX_NODES = 4_000_000

class JournalCode(IntEnum):
    OK = 0
    INVALID = 1
    AUTHENTICATION = 2
    IO = 3
    BUSY = 4
    STALE = 5
    LEGACY_PRESENT = 6
    OVERFLOW = 7
    UNAVAILABLE = 8
    UNCERTAIN = 9
    CLEANUP = 10


class WriteExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


class MappedJournalError(ResidentCheckpointError):
    def __init__(self, code: JournalCode, *, extent: WriteExtent = WriteExtent.NOT_APPLIED,
                 system: int = 0, cleanup: int = 0):
        self.code, self.extent, self.system, self.cleanup = code, extent, system, cleanup
        super().__init__(f"resident mapped journal {code.name.lower()}; extent={extent.name.lower()}; "
                         f"errno={system}; cleanup={cleanup}")


def _plain(value: Any, depth: int = 0, nodes: list[int] | None = None) -> bool:
    if nodes is None:
        nodes = [0]
    nodes[0] += 1
    if depth > 128 or nodes[0] > MAX_NODES:
        return False
    if value is None or type(value) in (str, bool):
        return True
    if type(value) is int:
        return -(2**63) <= value < 2**64
    if type(value) is float:
        return math.isfinite(value)
    if isinstance(value, (list, tuple)):
        return depth < 128 and all(_plain(child, depth+1, nodes) for child in value)
    if isinstance(value, dict):
        return depth < 128 and all(type(k) is str and _plain(v, depth+1, nodes) for k,v in value.items())
    return False


def _pack_native(value: Any, *, default: Callable[[Any], Any] | None = None) -> bytes:
    # The native SAX reader is the validation authority. No recursive
    # Python reflection pass is needed on the selected native path.
    try:
        data = msgpack.packb(value, use_bin_type=True, default=default)
    except (ValueError, TypeError, OverflowError) as exc:
        raise MappedJournalError(JournalCode.INVALID) from exc
    if not isinstance(data, bytes) or not data or len(data) > MAX_RECORD:
        raise MappedJournalError(JournalCode.OVERFLOW)
    return data


def _pack(value: Any) -> bytes:
    if not _plain(value):
        raise MappedJournalError(JournalCode.INVALID)
    return _pack_native(value)

def _object_pairs(items: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in items:
        if type(key) is not str or key in result:
            raise MappedJournalError(JournalCode.INVALID)
        result[key] = value
    return result


def _unpack_native(data: bytes) -> Any:
    """Deserialize a value furnished by the validated native journal owner.

    This is a value converter, not an independent snapshot validator. The
    native owner authenticates records, verifies the indexed schema, and
    encodes only bounded plain values before publishing the reply.
    """
    try:
        return msgpack.unpackb(data, raw=False, strict_map_key=True, object_pairs_hook=_object_pairs,
                               max_array_len=MAX_NODES, max_map_len=MAX_NODES, max_str_len=MAX_RECORD)
    except (ValueError, TypeError, OverflowError) as exc:
        raise MappedJournalError(JournalCode.INVALID) from exc



def unpack_complete_history(capture: NativeHistoryCapture) -> list[dict[str, Any]]:
    """Convert a full owner receipt into the established checkpoint DTO.

    The history owner has already encoded each turn. Check only the detached
    receipt identity, complete extent and ordering; do not decode message IR.
    Partial captures cannot be used here.
    """
    value = _unpack_native(capture.read_payload())
    table, keys = capture.cursor
    if (not isinstance(value, dict) or
            set(value) != {"table", "prior_table", "prior", "keys", "changed"} or
            not table or value["table"] != table or value["prior_table"] != 0 or
            value["prior"] != [] or value["keys"] != [list(key) for key in keys]):
        raise MappedJournalError(JournalCode.INVALID)
    rows = value["changed"]
    if (not isinstance(rows, list) or len(rows) != len(keys) or
            any(not isinstance(row, dict) or row.get("turn_id") != key[0]
                for row, key in zip(rows, keys, strict=True))):
        raise MappedJournalError(JournalCode.INVALID)
    return rows


def materialize_reset_recovery(shell: dict[str, Any], capture: NativeResetArchiveCapture) -> dict[str, Any]:
    """Explicit cold rollback bridge; the normal reset keeps native bytes."""
    modules = shell.get("modules")
    if not isinstance(modules, dict):
        raise MappedJournalError(JournalCode.INVALID)
    memory = modules.get("memory")
    if not isinstance(memory, dict) or not isinstance(memory.get("payload"), dict):
        raise MappedJournalError(JournalCode.INVALID)
    payload = memory["payload"]
    root = payload.get("history_root")
    if (payload.get("l1_turns") != [] or not isinstance(root, dict)
            or root.get("incarnation") != capture.incarnation):
        raise MappedJournalError(JournalCode.INVALID)
    # Never mutate the detached shell or attach a partial capture.
    restored = {**payload, "l1_turns": unpack_complete_history(capture.history.read())}
    return {**shell, "modules": {**modules, "memory": {**memory, "payload": restored}}}


def _unpack(data: bytes) -> Any:
    value = _unpack_native(data)
    if not _plain(value):
        raise MappedJournalError(JournalCode.INVALID)
    return value


def interrupt_active_resident_turns(snapshot: dict[str, object]) -> dict[str, object]:
    """Resident checkpoints restore context, never an in-flight continuation."""

    prepared = deepcopy(snapshot)
    modules = prepared.get("modules")
    if not isinstance(modules, dict):
        return prepared
    memory = modules.get("memory")
    if not isinstance(memory, dict):
        return prepared
    payload = memory.get("payload")
    if not isinstance(payload, dict):
        return prepared
    turns = payload.get("l1_turns")
    if not isinstance(turns, list):
        return prepared
    for raw_turn in turns:
        if not isinstance(raw_turn, dict) or raw_turn.get("state") != "active":
            continue
        raw_turn["state"] = "interrupted"
        metadata = raw_turn.get("metadata")
        normalized_metadata = dict(metadata) if isinstance(metadata, dict) else {}
        normalized_metadata["interrupt_reason"] = "resident process restart"
        raw_turn["metadata"] = normalized_metadata
    return prepared
