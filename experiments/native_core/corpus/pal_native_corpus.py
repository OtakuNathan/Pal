"""Verified read-only access to one immutable offline fixture package.

This module implements the frozen ``experiments/native_core/contracts/
pal_native_corpus.pyi`` surface: ``open_fixture(file, script, wire, sha256)``
verifies one package and returns a ``FixtureView`` whose ``records(stream)``
cursors stream a single stream in package order without buffering the run.

Package format (authored by ``author_corpus.py``; readers never synthesize it)::

    #pal-native-corpus/1<TAB>{"format":1,"script":... ,"wire":..., "streams":[...]}
    <stream><TAB><record JSON>
    ...

Every record is one JSON object whose members are exactly the declared public
keys in the declared order. ``ProviderFrame.payload`` is tagged so that exact
wire bytes and ordered JSON stay distinguishable: ``{"kind":"bytes",
"value":"<std base64>"}`` or ``{"kind":"json","value":<JSON>}``. The stream tag
is one of the six ``Stream`` names, records are grouped per stream in
``STREAM_NAMES`` order, and the SHA-256 of all package bytes is carried by the
package file name, so a selection resolves without a mutable index.
"""

from __future__ import annotations

import base64
import binascii
import hashlib
import json
import re
from collections.abc import Iterator
from pathlib import Path
from typing import Any, Final

REPLAY_NAMES: Final[tuple[str, ...]] = (
    "ordinary", "priority_and_barriers", "stale_teardown", "stop_before_accept",
    "stop_after_accept", "restart", "revoked_tool", "outbox_rejection",
    "remote_failure", "transport_loss", "long_history",
)
WIRE_NAMES: Final[tuple[str, ...]] = ("openai_completion", "anthropic_messages")
GATE_NAMES: Final[tuple[str, ...]] = (
    "model_stream_open", "first_tool_in_flight", "accepted_round_saved", "delivery_pending",
)
FAULT_NAMES: Final[tuple[str, ...]] = (
    "schema", "stale", "unavailable", "revoked", "cancelled", "outbox_rejected",
    "closure_pending", "transport", "unsupported",
)
SITE_NAMES: Final[tuple[str, ...]] = (
    "authority_check", "tool_after_issue", "outbox_before_accept", "remote_delivery",
    "memory_close", "close_checkpoint", "close_receipt",
)
STREAM_NAMES: Final[tuple[str, ...]] = (
    "ingress", "tool_schemas", "provider_frames", "tool_responses",
    "transport_responses", "schedule",
)
MAGIC: Final[str] = "#pal-native-corpus/1"
FORMAT_VERSION: Final[int] = 1

_DIGEST = re.compile(r"[0-9a-f]{64}")
_REPLY_ID = re.compile(r"reply:[1-9][0-9]*")

_HEADER_KEYS = ("format", "script", "wire", "streams")
_INGRESS_KEYS = ("message_id", "text", "binding")
_SCHEMA_KEYS = ("name", "description", "input_schema")
_FRAME_KEYS = ("incarnation", "request", "frame", "payload", "last")
_RETURN_KEYS = ("incarnation", "call_id", "outcome", "value")
_ERROR_KEYS = ("incarnation", "call_id", "outcome", "error_code", "message")
_DELIVERED_KEYS = ("incarnation", "reply_id", "outcome")
_FAILURE_KEYS = ("incarnation", "reply_id", "outcome", "diagnostic")
_STEP_KEYS = ("incarnation", "boundary", "occurrence", "stimulus", "fault")
_FAULT_STEP_KEYS = _STEP_KEYS + ("site", "visit")

__all__ = [
    "FixtureError", "FixtureView", "open_fixture", "REPLAY_NAMES", "WIRE_NAMES",
    "GATE_NAMES", "FAULT_NAMES", "SITE_NAMES", "STREAM_NAMES",
]


class FixtureError(RuntimeError):
    """Diagnostic fixture failure: missing, mismatched, truncated or malformed.

    A read error, an unexpected record or a correlation mismatch is never the
    end of a stream and never selects neighboring data.
    """


def open_fixture(file: Path, script: str, wire: str, sha256: str) -> "FixtureView":
    """Verify one immutable package and publish an independent reading view.

    Raises ``FixtureError`` before any record is exposed when the expected
    digest, the selection, the schema, a discriminant, record order or a static
    correlation does not hold. Cursors opened later by ``records()`` stream the
    already verified package; ``close()`` invalidates them idempotently.
    """
    if script not in REPLAY_NAMES:
        raise FixtureError(f"unknown replay script {script!r}")
    if wire not in WIRE_NAMES:
        raise FixtureError(f"unknown wire {wire!r}")
    if _DIGEST.fullmatch(sha256) is None:
        raise FixtureError("expected SHA-256 must be 64 lowercase hex digits")
    path = Path(file)
    if not path.is_file():
        raise FixtureError(f"{path}: fixture package is missing or not a regular file")
    _verify_package(path, script, wire, sha256)
    return FixtureView(path, script, wire, sha256)


class FixtureView:
    """Each records() opens an independent streaming cursor in package order.

    Records are consumer-owned; mutation cannot affect this or another cursor.
    Long history uses the same six streams. Exhaustion means verified stream end.
    """

    __slots__ = ("_path", "_script", "_wire", "_digest", "_closed")

    def __init__(self, path: Path, script: str, wire: str, digest: str) -> None:
        self._path = path
        self._script = script
        self._wire = wire
        self._digest = digest
        self._closed = False

    def __repr__(self) -> str:
        state = "closed" if self._closed else "reading"
        return f"FixtureView({self._script!r}, {self._wire!r}, {self._digest[:12]}..., {state})"

    def records(self, stream: str) -> Iterator[dict[str, Any]]:
        """Open an independent cursor for ``stream`` (see the stub for overloads)."""
        if stream not in STREAM_NAMES:
            raise FixtureError(f"unknown fixture stream {stream!r}")
        if self._closed:
            raise FixtureError("fixture view is closed; its cursors were released")
        return self._cursor(stream)

    def close(self) -> None:
        """Release this run's readers, invalidating its cursors; idempotent."""
        self._closed = True

    def _cursor(self, stream: str) -> Iterator[dict[str, Any]]:
        try:
            handle = self._path.open("rb")
        except OSError as exc:
            raise FixtureError(f"{self._path}: cannot open fixture package: {exc}") from exc
        with handle:
            _read_header(handle, self._path, self._script, self._wire)
            try:
                for number, raw in enumerate(handle, start=2):
                    if self._closed:
                        raise FixtureError("fixture view is closed; its cursors were released")
                    tag, body = _split_line(raw, self._path, number)
                    if tag != stream:
                        continue
                    record = _parse_json(body, self._path, number, stream)
                    yield _assembly_record(stream, record, self._path, number)
            except OSError as exc:
                raise FixtureError(f"{self._path}: read error: {exc}") from exc


def _verify_package(path: Path, script: str, wire: str, expected: str) -> None:
    actual = _file_digest(path)
    if actual != expected:
        raise FixtureError(f"{path}: SHA-256 {actual} does not match expected {expected}")
    verifier = _PackageVerifier(path, script, wire)
    try:
        with path.open("rb") as handle:
            header = _parse_header(handle.readline(), path, 1)
            if tuple(header) != _HEADER_KEYS:
                raise FixtureError(f"{path}: header keys {tuple(header)!r} are not {_HEADER_KEYS!r}")
            if type(header["format"]) is not int or header["format"] != FORMAT_VERSION:
                raise FixtureError(f"{path}: unsupported package format {header['format']!r}")
            if header["script"] != script or header["wire"] != wire:
                raise FixtureError(
                    f"{path}: package selection {header['script']!r}/{header['wire']!r} "
                    f"does not match requested {script!r}/{wire!r}"
                )
            if list(header["streams"]) != list(STREAM_NAMES):
                raise FixtureError(f"{path}: header streams {header['streams']!r} are not the six declared streams")
            for number, raw in enumerate(handle, start=2):
                tag, body = _split_line(raw, path, number)
                if tag not in STREAM_NAMES:
                    raise FixtureError(f"{path}: line {number}: unknown stream tag {tag!r}")
                verifier.feed(tag, _parse_json(body, path, number, tag), number)
    except OSError as exc:
        raise FixtureError(f"{path}: cannot read fixture package: {exc}") from exc
    verifier.finish()


def _file_digest(path: Path) -> str:
    """Stream the immutable bytes once; a read error is a diagnostic, not EOF."""
    digest = hashlib.sha256()
    try:
        with path.open("rb") as handle:
            for chunk in iter(lambda: handle.read(1 << 16), b""):
                digest.update(chunk)
    except OSError as exc:
        raise FixtureError(f"{path}: cannot read fixture package: {exc}") from exc
    return digest.hexdigest()


def _read_header(handle: Any, path: Path, script: str, wire: str) -> None:
    """Re-check the immutable header a cursor is about to stream over."""
    header = _parse_header(handle.readline(), path, 1)
    if tuple(header) != _HEADER_KEYS:
        raise FixtureError(f"{path}: header keys {tuple(header)!r} are not {_HEADER_KEYS!r}")
    if type(header["format"]) is not int or header["format"] != FORMAT_VERSION:
        raise FixtureError(f"{path}: unsupported package format {header['format']!r}")
    if header["script"] != script or header["wire"] != wire:
        raise FixtureError(f"{path}: package selection no longer matches {script!r}/{wire!r}")
    if list(header["streams"]) != list(STREAM_NAMES):
        raise FixtureError(f"{path}: header streams {header['streams']!r} are not the six declared streams")


def _parse_header(raw: bytes, path: Path, number: int) -> dict[str, Any]:
    tag, body = _split_line(raw, path, number)
    if tag != MAGIC:
        raise FixtureError(f"{path}: line {number}: not a {MAGIC} package header")
    header = _parse_json(body, path, number, "header")
    if not isinstance(header, dict):
        raise FixtureError(f"{path}: line {number}: header must be a JSON object")
    return header


def _split_line(raw: bytes, path: Path, number: int) -> tuple[str, str]:
    if not raw.endswith(b"\n"):
        raise FixtureError(f"{path}: line {number}: package lines must end with LF")
    try:
        text = raw[:-1].decode("utf-8")
    except UnicodeDecodeError as exc:
        raise FixtureError(f"{path}: line {number}: not valid UTF-8: {exc}") from exc
    tag, tab, body = text.partition("\t")
    if not tab:
        raise FixtureError(f"{path}: line {number}: missing TAB separator")
    return tag, body


def _parse_json(body: str, path: Path, number: int, what: str) -> Any:
    try:
        return json.loads(body)
    except ValueError as exc:
        raise FixtureError(f"{path}: line {number}: malformed {what} JSON: {exc}") from exc


def _assembly_record(stream: str, record: Any, path: Path, number: int) -> dict[str, Any]:
    """Turn one stored record into its consumer-owned public shape."""
    if stream != "provider_frames":
        return record
    _expect_keys(record, _FRAME_KEYS, path, number, stream)
    record["payload"] = _decode_payload(record["payload"], path, number)
    return record


def _decode_payload(value: Any, path: Path, number: int) -> Any:
    _expect_keys(value, ("kind", "value"), path, number, "provider frame payload")
    kind = value["kind"]
    raw = value["value"]
    if kind == "json":
        return raw
    if kind != "bytes":
        raise FixtureError(f"{path}: line {number}: unknown payload tag {kind!r}")
    if not isinstance(raw, str):
        raise FixtureError(f"{path}: line {number}: byte payload must be base64 text")
    try:
        return base64.b64decode(raw.encode("ascii"), validate=True)
    except (binascii.Error, UnicodeEncodeError) as exc:
        raise FixtureError(f"{path}: line {number}: malformed base64 payload: {exc}") from exc


def _expect_keys(record: Any, keys: tuple[str, ...], path: Path, number: int, what: str) -> None:
    if not isinstance(record, dict):
        raise FixtureError(f"{path}: line {number}: {what} must be a JSON object")
    present = tuple(record)
    if present != keys:
        raise FixtureError(f"{path}: line {number}: {what} keys {present!r} do not match {keys!r}")


def _expect_ordinal(record: dict[str, Any], key: str, path: Path, number: int) -> int:
    value = record[key]
    if type(value) is not int or value < 1:
        raise FixtureError(f"{path}: line {number}: {key} must be a positive integer")
    return value


def _expect_text(record: dict[str, Any], key: str, path: Path, number: int, *, empty: bool = False) -> str:
    value = record[key]
    if not isinstance(value, str) or (not empty and not value.strip()):
        raise FixtureError(f"{path}: line {number}: {key} must be a non-empty string")
    return value


def _expect_member(record: dict[str, Any], key: str, names: tuple[str, ...], path: Path, number: int) -> str:
    value = record[key]
    if value not in names:
        raise FixtureError(f"{path}: line {number}: {key} {value!r} is not one of {names!r}")
    return value


def _expect_bool(record: dict[str, Any], key: str, path: Path, number: int) -> bool:
    value = record[key]
    if type(value) is not bool:
        raise FixtureError(f"{path}: line {number}: {key} must be a boolean")
    return value


class _PackageVerifier:
    """Streaming verification of schema, discriminants, order and correlations.

    Only bounded per-stream state is retained (identity sets and the current
    group cursor), so a long package verifies without buffering its records.
    """

    def __init__(self, path: Path, script: str, wire: str) -> None:
        self.path = path
        self.script = script
        self.wire = wire
        self._stream_rank = -1
        self._counts = dict.fromkeys(STREAM_NAMES, 0)
        self._ingress_ids: set[str] = set()
        self._schema_names: set[str] = set()
        self._group_inc = 0
        self._group_request = 0
        self._group_frames = 0
        self._group_open = False
        self._calls: set[tuple[int, str]] = set()
        self._tool_incarnation = 0
        self._reply_next: dict[int, int] = {}
        self._transport_incarnation = 0
        self._schedule_occurrence: dict[tuple[int, str], int] = {}

    def feed(self, stream: str, record: Any, number: int) -> None:
        rank = STREAM_NAMES.index(stream)
        if rank < self._stream_rank:
            raise FixtureError(
                f"{self.path}: line {number}: stream {stream!r} is not grouped in {STREAM_NAMES!r} order"
            )
        self._stream_rank = rank
        self._counts[stream] += 1
        getattr(self, f"_feed_{stream}")(record, number)

    def finish(self) -> None:
        if self._group_open:
            raise FixtureError(f"{self.path}: provider frame group {self._group_inc}/{self._group_request} has no last frame")
        for stream in ("ingress", "tool_schemas", "provider_frames"):
            if not self._counts[stream]:
                raise FixtureError(f"{self.path}: package has no {stream} records")

    def _feed_ingress(self, record: Any, number: int) -> None:
        _expect_keys(record, _INGRESS_KEYS, self.path, number, "ingress record")
        message_id = _expect_text(record, "message_id", self.path, number)
        _expect_text(record, "text", self.path, number)
        _expect_text(record, "binding", self.path, number)
        if message_id in self._ingress_ids:
            raise FixtureError(f"{self.path}: line {number}: duplicate ingress message_id {message_id!r}")
        self._ingress_ids.add(message_id)

    def _feed_tool_schemas(self, record: Any, number: int) -> None:
        _expect_keys(record, _SCHEMA_KEYS, self.path, number, "tool schema record")
        name = _expect_text(record, "name", self.path, number)
        _expect_text(record, "description", self.path, number, empty=True)
        if not isinstance(record["input_schema"], dict):
            raise FixtureError(f"{self.path}: line {number}: input_schema must be a JSON object")
        if name in self._schema_names:
            raise FixtureError(f"{self.path}: line {number}: duplicate tool name {name!r}")
        self._schema_names.add(name)

    def _feed_provider_frames(self, record: Any, number: int) -> None:
        _expect_keys(record, _FRAME_KEYS, self.path, number, "provider frame record")
        incarnation = _expect_ordinal(record, "incarnation", self.path, number)
        request = _expect_ordinal(record, "request", self.path, number)
        frame = _expect_ordinal(record, "frame", self.path, number)
        _expect_keys(record["payload"], ("kind", "value"), self.path, number, "provider frame payload")
        if record["payload"]["kind"] not in ("bytes", "json"):
            raise FixtureError(f"{self.path}: line {number}: unknown payload tag {record['payload']['kind']!r}")
        last = _expect_bool(record, "last", self.path, number)
        self._expect_not_restored(incarnation, number)
        if self.script == "restart" and request != 1:
            raise FixtureError(
                f"{self.path}: line {number}: a restart slice ends at accepted_round_saved "
                f"and may not carry a post-cut send (request {request})"
            )
        group = (incarnation, request)
        if self._group_open and group == (self._group_inc, self._group_request):
            if frame != self._group_frames + 1:
                raise FixtureError(
                    f"{self.path}: line {number}: frame {frame} is not consecutive after {self._group_frames}"
                )
        else:
            if self._group_open:
                raise FixtureError(
                    f"{self.path}: line {number}: request group {group[0]}/{group[1]} "
                    f"starts before {self._group_inc}/{self._group_request} is complete"
                )
            if frame != 1:
                raise FixtureError(f"{self.path}: line {number}: request group must start at frame 1")
            self._expect_next_group(incarnation, request, number)
            self._group_inc, self._group_request = incarnation, request
        self._group_frames = frame
        self._group_open = not last

    def _expect_next_group(self, incarnation: int, request: int, number: int) -> None:
        if self._group_inc == 0:
            if incarnation != 1 or request != 1:
                raise FixtureError(f"{self.path}: line {number}: first request group must be 1/1")
            return
        if incarnation == self._group_inc:
            expected = self._group_request + 1
        elif incarnation == self._group_inc + 1:
            expected = 1
        else:
            raise FixtureError(
                f"{self.path}: line {number}: incarnation {incarnation} does not follow "
                f"{self._group_inc} without gaps"
            )
        if request != expected:
            raise FixtureError(
                f"{self.path}: line {number}: request ordinal {request} does not follow {expected} "
                f"in incarnation {incarnation}"
            )

    def _expect_not_restored(self, incarnation: int, number: int) -> None:
        """A restart slice is cut at accepted_round_saved: incarnation 2 has no rows."""
        if self.script == "restart" and incarnation != 1:
            raise FixtureError(
                f"{self.path}: line {number}: incarnation {incarnation} is restore-only in a "
                "restart slice and may not carry rows"
            )

    def _feed_tool_responses(self, record: Any, number: int) -> None:
        if not isinstance(record, dict):
            raise FixtureError(f"{self.path}: line {number}: tool response must be a JSON object")
        outcome = record.get("outcome")
        if outcome == "return":
            _expect_keys(record, _RETURN_KEYS, self.path, number, "tool return record")
        elif outcome == "error":
            _expect_keys(record, _ERROR_KEYS, self.path, number, "tool error record")
            _expect_text(record, "error_code", self.path, number)
            _expect_text(record, "message", self.path, number)
        else:
            raise FixtureError(f"{self.path}: line {number}: unknown tool outcome {outcome!r}")
        incarnation = _expect_ordinal(record, "incarnation", self.path, number)
        self._expect_not_restored(incarnation, number)
        call_id = _expect_text(record, "call_id", self.path, number)
        if incarnation < self._tool_incarnation:
            raise FixtureError(
                f"{self.path}: line {number}: incarnation {incarnation} follows {self._tool_incarnation}"
            )
        self._tool_incarnation = incarnation
        key = (incarnation, call_id)
        if key in self._calls:
            raise FixtureError(f"{self.path}: line {number}: duplicate tool response for {call_id!r}")
        self._calls.add(key)

    def _feed_transport_responses(self, record: Any, number: int) -> None:
        if self.script == "restart":
            raise FixtureError(
                f"{self.path}: line {number}: a restart slice ends at accepted_round_saved "
                "and may not carry a transport response"
            )
        if not isinstance(record, dict):
            raise FixtureError(f"{self.path}: line {number}: transport response must be a JSON object")
        outcome = record.get("outcome")
        if outcome == "delivered":
            _expect_keys(record, _DELIVERED_KEYS, self.path, number, "delivery success record")
        elif outcome in ("failed", "uncertain"):
            _expect_keys(record, _FAILURE_KEYS, self.path, number, "delivery failure record")
            _expect_text(record, "diagnostic", self.path, number)
        else:
            raise FixtureError(f"{self.path}: line {number}: unknown delivery outcome {outcome!r}")
        incarnation = _expect_ordinal(record, "incarnation", self.path, number)
        reply_id = _expect_text(record, "reply_id", self.path, number)
        if _REPLY_ID.fullmatch(reply_id) is None:
            raise FixtureError(f"{self.path}: line {number}: reply_id {reply_id!r} is not 'reply:N'")
        if incarnation < self._transport_incarnation:
            raise FixtureError(
                f"{self.path}: line {number}: incarnation {incarnation} follows {self._transport_incarnation}"
            )
        self._transport_incarnation = incarnation
        expected = self._reply_next.get(incarnation, 1)
        if reply_id != f"reply:{expected}":
            raise FixtureError(
                f"{self.path}: line {number}: reply slot {reply_id!r} does not follow 'reply:{expected}'"
            )
        self._reply_next[incarnation] = expected + 1

    def _feed_schedule(self, record: Any, number: int) -> None:
        if not isinstance(record, dict):
            raise FixtureError(f"{self.path}: line {number}: schedule record must be a JSON object")
        fault = record.get("fault", "\0")
        if fault is None:
            _expect_keys(record, _STEP_KEYS, self.path, number, "rendezvous record")
        elif fault == "\0":
            raise FixtureError(f"{self.path}: line {number}: schedule record has no fault member")
        else:
            _expect_keys(record, _FAULT_STEP_KEYS, self.path, number, "fault step record")
            _expect_member(record, "fault", FAULT_NAMES, self.path, number)
            _expect_member(record, "site", SITE_NAMES, self.path, number)
            _expect_ordinal(record, "visit", self.path, number)
        incarnation = _expect_ordinal(record, "incarnation", self.path, number)
        self._expect_not_restored(incarnation, number)
        boundary = _expect_member(record, "boundary", GATE_NAMES, self.path, number)
        occurrence = _expect_ordinal(record, "occurrence", self.path, number)
        stimulus = _expect_member(record, "stimulus", REPLAY_NAMES, self.path, number)
        if stimulus != self.script:
            raise FixtureError(
                f"{self.path}: line {number}: stimulus {stimulus!r} is not the selected script {self.script!r}"
            )
        key = (incarnation, boundary)
        previous = self._schedule_occurrence.get(key)
        if previous is not None and occurrence < previous:
            raise FixtureError(
                f"{self.path}: line {number}: occurrence {occurrence} precedes {previous} "
                f"for {boundary!r} in incarnation {incarnation}"
            )
        self._schedule_occurrence[key] = occurrence
