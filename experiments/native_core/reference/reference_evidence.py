"""Serialized reference-origin evidence bridge.

``python_boundary_evidence`` owns the v1 format, lane encoding and storage. This
module only supplies actual observed fields in the declared order and keeps the
causal ids needed for immediate links. One writer, one lock: tool execution may
run on a worker thread while the resident observes on its own thread.
"""
from __future__ import annotations

import base64
import dataclasses
import enum
import threading
from collections.abc import Mapping, Sequence
from pathlib import Path
from typing import Any

JSON = Any


def jsonable(value: Any) -> JSON:
    """Convert one observed production value to the writer's JSON vocabulary."""
    if value is None or isinstance(value, (bool, int, float, str)):
        return value
    if isinstance(value, (bytes, bytearray)):
        return {"bytes": base64.b64encode(bytes(value)).decode("ascii")}
    if isinstance(value, Path):
        return str(value)
    if isinstance(value, enum.Enum):
        return value.value
    if isinstance(value, Mapping):
        return {str(key): jsonable(item) for key, item in value.items()}
    if isinstance(value, (list, tuple, set, frozenset)):
        return [jsonable(item) for item in value]
    if dataclasses.is_dataclass(value) and not isinstance(value, type):
        return {
            field.name: jsonable(getattr(value, field.name))
            for field in dataclasses.fields(value)
        }
    if hasattr(value, "model_dump"):
        try:
            return jsonable(value.model_dump(mode="json"))
        except Exception:
            pass
    return repr(value)


class EvidenceSession:
    """Thread-safe wrapper that also tracks the causal id of each observation."""

    def __init__(self, writer: Any) -> None:
        self._writer = writer
        self._lock = threading.RLock()
        self._lane_last: dict[str, Any] = {}
        self._closed = False

    def _causes(self, *lanes: str) -> list[Any]:
        """Cite only causes that precede this observation in stream order.

        Lane files are lane-major in the declared v1 order, so a cause may come
        from an earlier lane or from an earlier record of the same lane.
        """
        causes: list[Any] = []
        for lane in lanes:
            identifier = self._lane_last.get(lane)
            if identifier is not None and identifier not in causes:
                causes.append(identifier)
        return causes

    def _remember(self, lane: str, identifier: Any) -> Any:
        self._lane_last[lane] = identifier
        return identifier

    def resident(self, fields: Sequence[Any]) -> Any:
        with self._lock:
            if self._closed:
                return None
            identifier = self._writer.resident(jsonable(list(fields)), self._causes("resident"))
            return self._remember("resident", identifier)

    def history(self, subject: Any, boundary: str, ordered_turns: Any) -> Any:
        with self._lock:
            if self._closed:
                return None
            identifier = self._writer.history(
                subject, boundary, jsonable(ordered_turns), self._causes("resident", "history")
            )
            return self._remember("history", identifier)

    def provider(
        self,
        subject: Any,
        body: Any,
        prefix: Any,
        ordered_tools: Any,
        replay: Any,
        route: Any,
    ) -> Any:
        with self._lock:
            if self._closed:
                return None
            identifier = self._writer.provider(
                subject,
                jsonable(body),
                jsonable(prefix),
                jsonable(ordered_tools),
                jsonable(replay),
                jsonable(route),
                self._causes("resident", "provider"),
            )
            return self._remember("provider", identifier)

    def tool(self, subject: Any, stage: str, call_id: str, name: str, value: Any) -> Any:
        with self._lock:
            if self._closed:
                return None
            identifier = self._writer.tool(
                subject, stage, call_id, name, jsonable(value), self._causes("resident", "provider", "tool")
            )
            return self._remember("tool", identifier)

    def outbox(
        self, subject: Any, stage: str, reply_id: str | None, binding: Any, text: str
    ) -> Any:
        with self._lock:
            if self._closed:
                return None
            identifier = self._writer.outbox(
                subject,
                stage,
                reply_id,
                jsonable(binding),
                text,
                self._causes("resident", "outbox"),
            )
            return self._remember("outbox", identifier)

    def delivery(self, subject: Any, stage: str, reply_id: str, status: Any) -> Any:
        with self._lock:
            if self._closed:
                return None
            identifier = self._writer.delivery(
                subject, stage, reply_id, jsonable(status), self._causes("outbox", "delivery")
            )
            return self._remember("delivery", identifier)

    def closure(
        self,
        subject: Any,
        exit_kind: str,
        memory: str,
        point: str,
        fault: str | None,
        extent: Any,
        fenced: bool,
    ) -> Any:
        with self._lock:
            if self._closed:
                return None
            identifier = self._writer.closure(
                subject,
                exit_kind,
                memory,
                point,
                fault,
                jsonable(extent),
                bool(fenced),
                self._causes("resident", "closure"),
            )
            return self._remember("closure", identifier)

    def seal_restart_cut(self) -> None:
        with self._lock:
            if self._closed:
                return
            self._writer.seal_restart_cut()

    def finish(self) -> None:
        with self._lock:
            if self._closed:
                return
            self._writer.finish()
            self._closed = True

    def abort(self) -> None:
        with self._lock:
            if self._closed:
                return
            self._writer.abort()
            self._closed = True
