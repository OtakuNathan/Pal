"""Correlation cursors over one verified ``FixtureView``.

The corpus module owns the package, its verification and the record types. This
module only consumes them with the declared keys: model sends by request ordinal
per incarnation, tool bodies by accepted ``call_id``, remote responses by the
locally accepted reply receipt, and the schedule by Gate occurrence. A mismatch
fails the replay; it never serves a neighbouring record.
"""
from __future__ import annotations

from collections.abc import Iterator, Mapping
from typing import Any

from reference_schedule import GateStep, Schedule, ScheduleError


class FixtureCorrelationError(RuntimeError):
    """The actual run and the verified fixture disagree."""


def _positive(value: Any, field: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
        raise FixtureCorrelationError(f"fixture {field} must be a positive integer")
    return value


class FixtureStreams:
    """Independent streaming cursors owned by this child invocation."""

    def __init__(self, view: Any, *, script: str, wire: str) -> None:
        self._view = view
        self._script = script
        self._wire = wire
        self._ingress: Iterator[Mapping[str, Any]] = iter(view.records("ingress"))
        self._provider: Iterator[Mapping[str, Any]] = iter(view.records("provider_frames"))
        self._tools: Iterator[Mapping[str, Any]] = iter(view.records("tool_responses"))
        self._transport: Iterator[Mapping[str, Any]] = iter(view.records("transport_responses"))
        self._tool_schemas: tuple[Mapping[str, Any], ...] | None = None
        self._schedule: Schedule | None = None
        self._tool_buffer: dict[tuple[int, str], Mapping[str, Any]] = {}
        self._tool_order: list[tuple[int, str]] = []
        self._tool_consumed: set[tuple[int, str]] = set()
        self._transport_buffer: dict[tuple[int, str], Mapping[str, Any]] = {}
        self._transport_consumed: set[tuple[int, str]] = set()
        self._accepted_bindings: dict[tuple[int, str], str] = {}
        self._accepted_counts: dict[int, int] = {}
        self._bound_slots: set[tuple[int, str]] = set()

    # ── tool publication ────────────────────────────────────────────────
    def tool_schemas(self) -> tuple[Mapping[str, Any], ...]:
        """Published tool definitions in fixture order, read once."""
        if self._tool_schemas is None:
            records = tuple(self._view.records("tool_schemas"))
            names: set[str] = set()
            for record in records:
                name = str(record.get("name") or "").strip()
                if not name:
                    raise FixtureCorrelationError("tool schema record has an empty name")
                if name in names:
                    raise FixtureCorrelationError(f"duplicate tool schema name: {name!r}")
                if not isinstance(record.get("input_schema"), Mapping):
                    raise FixtureCorrelationError(f"tool {name!r} input_schema is not an object")
                names.add(name)
            self._tool_schemas = records
        return self._tool_schemas

    # ── schedule ────────────────────────────────────────────────────────
    @property
    def schedule(self) -> Schedule:
        if self._schedule is None:
            rows = tuple(self._view.records("schedule"))
            self._schedule = Schedule(rows, script=self._script)
        return self._schedule

    def reach(self, boundary: str, incarnation: int) -> tuple[GateStep, ...]:
        return self.schedule.reach(boundary, incarnation)

    def fault_for(self, site: str, incarnation: int) -> str | None:
        return self.schedule.fault_for(site, incarnation)

    # ── ingress ─────────────────────────────────────────────────────────
    def next_ingress(self) -> Mapping[str, Any] | None:
        """Next ordered user envelope, ``None`` at the verified stream end."""
        try:
            record = next(self._ingress)
        except StopIteration:
            return None
        if not str(record.get("message_id") or "").strip():
            raise FixtureCorrelationError("ingress record has an empty message_id")
        if not isinstance(record.get("text"), str):
            raise FixtureCorrelationError("ingress record text is not a string")
        if not str(record.get("binding") or "").strip():
            raise FixtureCorrelationError("ingress record has an empty binding")
        return record

    # ── provider frames ─────────────────────────────────────────────────
    def next_provider_group(self, incarnation: int, request: int) -> tuple[Any, ...]:
        """The contiguous frame group for one actual model send.

        Each incarnation opens its own view from the package start, so a
        resumed incarnation first skips the whole groups a previous process
        already consumed. Frames are never lent forward from another request.
        """
        expected_incarnation = _positive(incarnation, "incarnation")
        expected_request = _positive(request, "request")
        payloads: list[Any] = []
        expected_frame = 1
        while True:
            try:
                frame = next(self._provider)
            except StopIteration as end:
                raise FixtureCorrelationError(
                    "fixture provider frames ended before model send "
                    f"incarnation={expected_incarnation} request={expected_request}"
                ) from end
            frame_incarnation = _positive(frame.get("incarnation"), "incarnation")
            identity = (frame_incarnation, frame.get("request"))
            if frame_incarnation < expected_incarnation:
                # A previous incarnation's group: consume it whole, never serve it.
                while not frame.get("last"):
                    try:
                        frame = next(self._provider)
                    except StopIteration as end:
                        raise FixtureCorrelationError(
                            "fixture provider frames ended inside an earlier "
                            "incarnation's request group"
                        ) from end
                continue
            if identity != (expected_incarnation, expected_request):
                raise FixtureCorrelationError(
                    "fixture provider frame does not match the actual model send: "
                    f"expected {(expected_incarnation, expected_request)}, got {identity}"
                )
            if _positive(frame.get("frame"), "frame") != expected_frame:
                raise FixtureCorrelationError(
                    "fixture provider frames are not consecutive within a request group"
                )
            payload = frame.get("payload")
            if not isinstance(payload, (bytes, bytearray, Mapping, list)):
                raise FixtureCorrelationError(
                    "fixture frame payload is neither wire bytes nor JSON"
                )
            expected_frame += 1
            payloads.append(payload)
            if frame.get("last"):
                return tuple(payloads)

    # ── tool responses ──────────────────────────────────────────────────
    def tool_response(self, incarnation: int, call_id: str) -> Mapping[str, Any]:
        """Consume the body for one authorized call exactly once."""
        normalized = str(call_id or "")
        if not normalized:
            raise FixtureCorrelationError("tool call has an empty call_id")
        key = (incarnation, normalized)
        if key in self._tool_consumed:
            raise FixtureCorrelationError(
                f"tool response for call_id {normalized!r} was consumed twice"
            )
        while key not in self._tool_buffer:
            try:
                row = next(self._tools)
            except StopIteration as end:
                raise FixtureCorrelationError(
                    f"fixture has no tool response for call_id {normalized!r}"
                ) from end
            self._remember_tool_row(row)
        self._tool_consumed.add(key)
        return self._tool_buffer.pop(key)

    def _remember_tool_row(self, row: Mapping[str, Any]) -> None:
        key = (row.get("incarnation"), str(row.get("call_id") or ""))
        if key in self._tool_buffer or key in self._tool_consumed:
            raise FixtureCorrelationError(
                f"duplicate fixture tool response for call_id {key[1]!r}"
            )
        if row.get("outcome") not in ("return", "error"):
            raise FixtureCorrelationError("fixture tool response has an unknown outcome")
        self._tool_buffer[key] = row
        self._tool_order.append(key)

    def fixture_tool_call_ids(self, incarnation: int) -> tuple[str, ...]:
        """The fixture's ordered tool call ids for one incarnation (no body use)."""
        while True:
            try:
                row = next(self._tools)
            except StopIteration:
                break
            self._remember_tool_row(row)
        return tuple(
            call_id for row_incarnation, call_id in self._tool_order
            if row_incarnation == incarnation
        )

    # ── transport responses ─────────────────────────────────────────────
    def bind_accepted_reply(self, incarnation: int, receipt_id: str) -> str:
        """Bind the next fixture slot to the actual local acceptance receipt."""
        actual = str(receipt_id or "")
        if not actual:
            raise FixtureCorrelationError("local acceptance returned an empty receipt id")
        key = (incarnation, actual)
        if key in self._accepted_bindings:
            raise FixtureCorrelationError(f"reply receipt {actual!r} was bound twice")
        ordinal = self._accepted_counts.get(incarnation, 0) + 1
        self._accepted_counts[incarnation] = ordinal
        slot = f"reply:{ordinal}"
        if (incarnation, slot) in self._bound_slots:
            raise FixtureCorrelationError(f"fixture reply slot {slot!r} was bound twice")
        self._bound_slots.add((incarnation, slot))
        self._accepted_bindings[key] = slot
        return slot

    def transport_response(self, incarnation: int, receipt_id: str) -> Mapping[str, Any]:
        """Remote outcome for the actual transported locally accepted id."""
        actual = str(receipt_id or "")
        slot = self._accepted_bindings.get((incarnation, actual))
        if slot is None:
            raise FixtureCorrelationError(
                f"transport lookup for an unbound reply receipt: {actual!r}"
            )
        key = (incarnation, slot)
        if key in self._transport_consumed:
            raise FixtureCorrelationError(f"transport response {slot!r} was consumed twice")
        while key not in self._transport_buffer:
            try:
                row = next(self._transport)
            except StopIteration as end:
                raise FixtureCorrelationError(
                    f"fixture has no transport response for {slot!r}"
                ) from end
            row_key = (row.get("incarnation"), str(row.get("reply_id") or ""))
            if row_key in self._transport_buffer or row_key in self._transport_consumed:
                raise FixtureCorrelationError(
                    f"duplicate fixture transport response for {row_key[1]!r}"
                )
            if row.get("outcome") not in ("delivered", "failed", "uncertain"):
                raise FixtureCorrelationError("fixture transport response has an unknown outcome")
            self._transport_buffer[row_key] = row
        self._transport_consumed.add(key)
        return self._transport_buffer.pop(key)

    # ── restore-only incarnation ────────────────────────────────────────
    def assert_no_orphan_rows(self, incarnation: int) -> None:
        """A restore-only incarnation owns no send, body or transport row."""
        for iterator, label in (
            (self._provider, "provider_frames"),
            (self._tools, "tool_responses"),
            (self._transport, "transport_responses"),
        ):
            for row in iterator:
                if _positive(row.get("incarnation"), "incarnation") >= incarnation:
                    raise FixtureCorrelationError(
                        f"{label} holds a row for restore-only incarnation {incarnation}"
                    )
        for key in self._tool_order:
            if key[0] >= incarnation:
                raise FixtureCorrelationError(
                    f"tool_responses holds a row for restore-only incarnation {incarnation}"
                )

    def close(self) -> None:
        self._view.close()


__all__ = ["FixtureCorrelationError", "FixtureStreams", "ScheduleError"]
