"""Shared comparable-evidence v1 writer for both origins.

The module is importable as ``pal_native_evidence`` from
``experiments/native_core/evidence``; the native edge and the Python reference
both use this one implementation on their own owner thread.

The native edge and the Python reference feed observed fields and immediate
cause IDs here. This module owns the lane payload arrays, the comparable
identity policy, artifact storage and finalization; it never reads a corpus,
runs a session or rewrites an observed stage.

Payload arrays begin ``[turn, generation, round, ...]`` with ``null`` for absent
fields, turns by their opening ID and 1-based rounds. Each writer method then
appends the lane tail declared in python_edge.hpp. ``resident(fields)`` receives
the complete array already projected by ``project_resident`` (or the reference's
equivalent decision), so no writer re-derives a mark or a status.

Comparable identity policy: opaque runtime-generated turn, message and reply IDs
in identity positions are relabeled by kind and first definition ordinal, and
every reference to the same value keeps the same label. This is the only rewrite
applied to an observation; fixture-supplied text, wire bytes, keys and ordering
are stored verbatim. Both origins normalize through this one implementation, so
the reader yields directly comparable bytes. Diagnostic prose (Trace::detail) is
never written: producers do not pass it.
"""

from __future__ import annotations

import base64
import json
import math
import os
from collections.abc import Sequence
from pathlib import Path
from typing import IO, Any, Literal

from _evidence_format import (
    ABORT_NAME,
    COMPLETE_KEY,
    COUNT_PREFIX,
    CUT_COUNT_PREFIX,
    CUT_NAME,
    FORMAT,
    FORMAT_KEY,
    HEADER_NAME,
    INCARNATIONS_KEY,
    LANES,
    LANE_ORDINAL,
    LOCK_NAME,
    EvidenceError,
    count_records,
    encode_record,
    incarnation_dir_name,
    lane_file_name,
    parse_pairs,
    read_text,
    render_pairs,
    write_atomic,
)

JSON = None | bool | int | float | str | list["JSON"] | dict[str, "JSON"]
Lane = Literal["resident", "history", "provider", "tool", "outbox", "delivery", "closure"]
Id = tuple[int, Lane, int]
Causes = Sequence[Id]
Subject = tuple[str | None, int | None, int | None]
Origin = Literal["native", "reference"]

_SCRIPTS = frozenset({
    "ordinary", "priority_and_barriers", "stale_teardown", "stop_before_accept",
    "stop_after_accept", "restart", "revoked_tool", "outbox_rejection",
    "remote_failure", "transport_loss", "long_history",
})
_WIRES = frozenset({"openai_completion", "anthropic_messages"})
_MARKS = frozenset({
    "queued_user", "reserved", "admission_refused", "safe_point", "effect_submitted",
    "effect_rejected", "effect_completed", "batch_accepted", "result_recorded",
    "stop_latched", "local_reply_accepted", "terminal_stream_accepted", "point_saved", "point_degraded",
    "program_finished", "cleanup_pending", "stale", "illegal", "released", "failure",
})
_TURN_KINDS = frozenset({"chat", "background"})
_OPERATIONS = frozenset({
    "open", "preflight", "interject", "generate", "accept", "invoke", "seal_round",
    "reply", "close_turn", "present_update", "compact",
})
_HISTORY_BOUNDARIES = frozenset({"admission", "round", "close", "restore"})
_FAULTS = frozenset({
    "schema", "stale", "unavailable", "revoked", "cancelled", "outbox_rejected",
    "closure_pending", "transport", "unsupported",
})
_EXIT_KINDS = frozenset({"completed", "interrupted", "aborted"})
_EXTENTS = frozenset({"not_applied", "applied", "uncertain"})
_MEMORY_STATES = frozenset({"closed", "pending", "unconfirmed"})
_CLOSE_POINTS = frozenset({"not_attempted", "saved", "degraded", "unconfirmed"})
_TOOL_STAGES = frozenset({"issue", "result", "fault"})
_OUTBOX_STAGES = frozenset({"accepted", "rejected", "uncertain"})
_DELIVERY_STAGES = frozenset({"delivered", "failed", "uncertain"})

_WRITING = "writing"
_FINISHED = "finished"
_ABORTED = "aborted"
_FAILED = "failed"


def _require(condition: object, message: str) -> None:
    if not condition:
        raise EvidenceError(message)


def _is_sha256(value: object) -> bool:
    return (
        isinstance(value, str)
        and len(value) == 64
        and all(character in "0123456789abcdefABCDEF" for character in value)
    )


def _optional_text(value: Any, where: str) -> str | None:
    if value is None:
        return None
    if not isinstance(value, str):
        raise EvidenceError(f"{where} must be a string or null")
    return value


def _optional_count(value: Any, where: str) -> int | None:
    if value is None:
        return None
    if not isinstance(value, int) or isinstance(value, bool) or value < 0:
        raise EvidenceError(f"{where} must be a non-negative integer or null")
    return value


def _normalized(value: Any, where: str) -> JSON:
    """Validate and copy one observed value into comparable JSON."""
    if value is None or isinstance(value, (bool, int, str)):
        return value
    if isinstance(value, float):
        if not math.isfinite(value):
            raise EvidenceError(f"{where}: non-finite number is not comparable JSON")
        return value
    if isinstance(value, (bytes, bytearray, memoryview)):
        raise EvidenceError(f"{where}: raw bytes are only valid as a provider body")
    if isinstance(value, (list, tuple)):
        return [_normalized(item, where) for item in value]
    if isinstance(value, dict):
        normalized: dict[str, JSON] = {}
        for key, item in value.items():
            if not isinstance(key, str):
                raise EvidenceError(f"{where}: object key {key!r} is not a string")
            normalized[key] = _normalized(item, where)
        return normalized
    raise EvidenceError(f"{where}: unsupported value of type {type(value).__name__}")


def _dumps(value: JSON) -> str:
    """Comparable JSON: production field order, no ASCII escaping, no NaN."""
    try:
        return json.dumps(
            value, ensure_ascii=False, allow_nan=False, separators=(",", ":"), sort_keys=False
        )
    except (TypeError, ValueError) as exc:  # pragma: no cover - guarded by _normalized
        raise EvidenceError(f"payload is not comparable JSON: {exc}") from exc


class _ComparableIds:
    """Labels opaque identity values by kind and first definition ordinal."""

    __slots__ = ("_labels", "_counts")

    def __init__(self) -> None:
        self._labels: dict[tuple[str, str], str] = {}
        self._counts: dict[str, int] = {}

    def label(self, kind: str, value: JSON) -> JSON:
        if not isinstance(value, str):
            return value
        key = (kind, value)
        existing = self._labels.get(key)
        if existing is not None:
            return existing
        ordinal = self._counts.get(kind, 0) + 1
        self._counts[kind] = ordinal
        label = f"{kind}-{ordinal}"
        self._labels[key] = label
        return label


def _relabel_identities(value: JSON, ids: _ComparableIds) -> JSON:
    """Relabel nested v1 identities: [turn, kind, generation(, op, sequence)]."""
    if isinstance(value, (list, tuple)):
        if (
            len(value) in (3, 5)
            and isinstance(value[0], str)
            and value[1] in _TURN_KINDS
        ):
            rewritten = list(value)
            rewritten[0] = ids.label("turn", value[0])
            return rewritten
        return [_relabel_identities(item, ids) for item in value]
    return value


class EvidenceWriter:
    """One serialized producer for a native or reference evidence directory.

    Handles are opened at construction and released by `finish` or `abort`. A
    writer never retains a borrowed producer value after a call: every lane
    method validates, copies and encodes its arguments before returning the
    observation ID that later causal links reference.
    """

    def __init__(
        self,
        *,
        evidence_dir: Path,
        origin: Origin,
        script: str,
        wire: str,
        corpus_sha256: str,
        incarnation: int,
        counts: dict[tuple[int, str], int],
    ) -> None:
        self._dir = evidence_dir
        self._origin = origin
        self._script = script
        self._wire = wire
        self._corpus_sha256 = corpus_sha256
        self._incarnation = incarnation
        self._counts = counts
        self._ordinals = {lane: 0 for lane in LANES}
        self._ids = _ComparableIds()
        self._state = _WRITING
        self._streams: dict[str, IO[bytes]] = {}
        for lane in LANES:
            path = self._dir / incarnation_dir_name(incarnation) / lane_file_name(lane)
            self._streams[lane] = open(path, "ab")

    # -- lane encoders -----------------------------------------------------

    def resident(self, fields: Sequence[JSON], causes: Causes) -> Id:
        values = list(fields)
        _require(len(values) == 7,
                 "resident fields must be [turn, generation, round, mark, "
                 "effect_kind, effect_sequence, decision_or_status]")
        mark = values[3]
        _require(mark in _MARKS, f"resident mark {mark!r} is not a v1 Mark spelling")
        turn = self._ids.label("turn", _optional_text(values[0], "resident turn"))
        generation = _optional_count(values[1], "resident generation")
        round_ = _optional_count(values[2], "resident round")
        effect_kind = _optional_text(values[4], "resident effect_kind")
        _require(effect_kind is None or effect_kind in _OPERATIONS,
                 f"resident effect_kind {effect_kind!r} is not a v1 TraceOp")
        effect_sequence = _optional_count(values[5], "resident effect_sequence")
        decision = self._resident_decision(mark, values[6])
        return self._append(
            "resident",
            [turn, generation, round_, mark, effect_kind, effect_sequence, decision],
            causes,
        )

    def history(self, subject: Subject, boundary: str, ordered_turns: JSON, causes: Causes) -> Id:
        _require(boundary in _HISTORY_BOUNDARIES,
                 f"history boundary {boundary!r} is not a v1 boundary "
                 "(admission, round, close or restore)")
        return self._append("history", self._prefix(subject) + [boundary, ordered_turns], causes)

    def provider(
        self,
        subject: Subject,
        body: bytes | JSON,
        prefix: JSON,
        ordered_tools: JSON,
        replay: JSON,
        route: JSON,
        causes: Causes,
    ) -> Id:
        return self._append(
            "provider",
            self._prefix(subject) + [self._provider_body(body), prefix, ordered_tools, replay, route],
            causes,
        )

    def tool(
        self,
        subject: Subject,
        stage: str,
        call_id: str,
        name: str,
        value: JSON,
        causes: Causes,
    ) -> Id:
        _require(stage in _TOOL_STAGES, f"tool stage {stage!r} is not issue, result or fault")
        _require(isinstance(call_id, str), "tool call_id must be a string")
        _require(isinstance(name, str), "tool name must be a string")
        return self._append("tool", self._prefix(subject) + [stage, call_id, name, value], causes)

    def outbox(
        self,
        subject: Subject,
        stage: str,
        reply_id: str | None,
        binding: JSON,
        text: str,
        causes: Causes,
    ) -> Id:
        _require(stage in _OUTBOX_STAGES, f"outbox stage {stage!r} is not accepted, rejected or uncertain")
        _require(isinstance(text, str), "outbox text must be a string")
        reply_text = _optional_text(reply_id, "outbox reply_id")
        labeled: JSON = (
            reply_text if reply_text is None else self._ids.label("reply", reply_text)
        )
        return self._append("outbox", self._prefix(subject) + [stage, labeled, binding, text], causes)

    def delivery(
        self,
        subject: Subject,
        stage: str,
        reply_id: str,
        status: JSON,
        causes: Causes,
    ) -> Id:
        _require(stage in _DELIVERY_STAGES, f"delivery stage {stage!r} is not delivered, failed or uncertain")
        _require(isinstance(reply_id, str), "delivery reply_id must be a string")
        return self._append(
            "delivery",
            self._prefix(subject) + [stage, self._ids.label("reply", reply_id), status],
            causes,
        )

    def closure(
        self,
        subject: Subject,
        exit_kind: str,
        memory: str,
        point: str,
        fault: str | None,
        extent: JSON,
        fenced: bool,
        causes: Causes,
    ) -> Id:
        _require(exit_kind in _EXIT_KINDS, f"closure exit_kind {exit_kind!r} is not a v1 ExitKind")
        _require(memory in _MEMORY_STATES, f"closure memory {memory!r} is not a v1 MemoryStatus")
        _require(point in _CLOSE_POINTS, f"closure point {point!r} is not a v1 ClosePoint")
        _require(fault is None or fault in _FAULTS,
                 f"closure fault {fault!r} is not a v1 FaultKind")
        _require(isinstance(extent, str) and extent in _EXTENTS,
                 f"closure extent {extent!r} is not a v1 Extent")
        _require(isinstance(fenced, bool), "closure fenced must be a boolean")
        return self._append(
            "closure",
            self._prefix(subject) + [exit_kind, memory, point, fault, extent, fenced],
            causes,
        )

    # -- lifecycle ---------------------------------------------------------

    def seal_restart_cut(self) -> None:
        self._require_writing()
        self._sync()
        markers = [
            (FORMAT_KEY, FORMAT),
            *[(f"{CUT_COUNT_PREFIX}.{lane}", str(self._ordinals[lane])) for lane in LANES],
        ]
        write_atomic(
            self._dir / incarnation_dir_name(self._incarnation) / CUT_NAME,
            render_pairs(markers),
        )

    def finish(self) -> None:
        if self._state == _WRITING:
            self._sync()
            counts = dict(self._counts)
            for lane in LANES:
                counts[(self._incarnation, lane)] = self._ordinals[lane]
            self._write_header(counts, complete=True, incarnations=self._incarnation)
            self._release()
            self._state = _FINISHED
            return
        if self._state == _FAILED:
            raise EvidenceError("evidence cannot be finalized after a failed write")
        raise EvidenceError(f"evidence writer is already {self._state}")

    def abort(self) -> None:
        if self._state == _FINISHED:
            raise EvidenceError("evidence writer is already finished")
        if self._state == _ABORTED:
            return
        self._close_streams(sync=False)
        write_atomic(self._dir / ABORT_NAME, render_pairs([(FORMAT_KEY, FORMAT)]))
        self._release()
        self._state = _ABORTED

    # -- internals ---------------------------------------------------------

    def _require_writing(self) -> None:
        if self._state == _WRITING:
            return
        raise EvidenceError(f"evidence writer is {self._state}; no further observations")

    def _prefix(self, subject: Subject) -> list[JSON]:
        try:
            turn, generation, round_ = subject
        except (TypeError, ValueError) as exc:
            raise EvidenceError("subject must be (turn, generation, round)") from exc
        return [
            self._ids.label("turn", _optional_text(turn, "subject turn")),
            _optional_count(generation, "subject generation"),
            _optional_count(round_, "subject round"),
        ]

    def _resident_decision(self, mark: Any, decision: JSON) -> JSON:
        if mark == "queued_user":
            _require(isinstance(decision, str), "queued_user decision is its message_id")
            return self._ids.label("message", decision)
        if mark == "local_reply_accepted":
            _require(isinstance(decision, str), "local_reply_accepted decision is its reply_id")
            return self._ids.label("reply", decision)
        if mark == "terminal_stream_accepted":
            _require(isinstance(decision, str), "terminal_stream_accepted decision is its update_id")
            return self._ids.label("stream", decision)
        return _relabel_identities(decision, self._ids)

    def _provider_body(self, body: bytes | JSON) -> JSON:
        if isinstance(body, (bytes, bytearray, memoryview)):
            return ["bytes", base64.b64encode(bytes(body)).decode("ascii")]
        return ["json", body]

    def _append(self, lane: Lane, payload: list[JSON], causes: Causes) -> Id:
        self._require_writing()
        normalized = _normalized(payload, f"{lane} payload")
        links = self._normalize_causes(causes, lane)
        ordinal = self._ordinals[lane] + 1
        line = encode_record(lane, self._incarnation, ordinal, links, _dumps(normalized))
        stream = self._streams[lane]
        try:
            stream.write(line)
            stream.flush()
        except OSError as exc:
            self._state = _FAILED
            raise EvidenceError(f"{lane}: evidence write failed: {exc}") from exc
        self._ordinals[lane] = ordinal
        self._counts[(self._incarnation, lane)] = ordinal
        return (self._incarnation, lane, ordinal)

    def _normalize_causes(self, causes: Causes, lane: Lane) -> list[tuple[int, str, int]]:
        links: list[tuple[int, str, int]] = []
        for cause in causes:
            try:
                incarnation, cause_lane, ordinal = cause
            except (TypeError, ValueError) as exc:
                raise EvidenceError(f"cause {cause!r} is not (incarnation, lane, ordinal)") from exc
            _require(
                isinstance(incarnation, int) and not isinstance(incarnation, bool)
                and 1 <= incarnation <= self._incarnation,
                f"cause {cause!r} names an unknown incarnation",
            )
            _require(cause_lane in LANE_ORDINAL, f"cause {cause!r} names an unknown lane")
            _require(
                isinstance(ordinal, int) and not isinstance(ordinal, bool) and ordinal >= 1,
                f"cause {cause!r} has no observation ordinal",
            )
            position = (incarnation, LANE_ORDINAL[cause_lane], ordinal)
            current = (self._incarnation, LANE_ORDINAL[lane], self._ordinals[lane] + 1)
            _require(position < current, f"cause {cause!r} does not precede this observation")
            _require(
                ordinal <= self._counts.get((incarnation, cause_lane), 0),
                f"cause {cause!r} has no earlier observation",
            )
            links.append((incarnation, cause_lane, ordinal))
        links.sort(key=lambda link: (link[0], LANE_ORDINAL[link[1]], link[2]))
        return [link for index, link in enumerate(links) if index == 0 or link != links[index - 1]]

    def _sync(self) -> None:
        for stream in self._streams.values():
            try:
                stream.flush()
                os.fsync(stream.fileno())
            except OSError as exc:
                self._state = _FAILED
                raise EvidenceError(f"evidence sync failed: {exc}") from exc

    def _close_streams(self, *, sync: bool) -> None:
        for stream in self._streams.values():
            try:
                if sync:
                    stream.flush()
                    os.fsync(stream.fileno())
            except OSError:
                pass
            finally:
                try:
                    stream.close()
                except OSError:
                    pass
        self._streams.clear()

    def _write_header(self, counts: dict[tuple[int, str], int], *, complete: bool,
                      incarnations: int) -> None:
        values: list[tuple[str, str]] = [
            (FORMAT_KEY, FORMAT),
            ("origin", self._origin),
            ("script", self._script),
            ("wire", self._wire),
            ("corpus_sha256", self._corpus_sha256),
            (INCARNATIONS_KEY, str(incarnations)),
            (COMPLETE_KEY, "true" if complete else "false"),
        ]
        for (incarnation, lane), count in sorted(
            counts.items(), key=lambda item: (item[0][0], LANE_ORDINAL[item[0][1]])
        ):
            values.append((f"{COUNT_PREFIX}.{incarnation}.{lane}", str(count)))
        write_atomic(self._dir / HEADER_NAME, render_pairs(values))

    def _release(self) -> None:
        self._close_streams(sync=False)
        lock = self._dir / LOCK_NAME
        try:
            lock.unlink()
        except FileNotFoundError:
            pass
        except OSError as exc:
            raise EvidenceError(f"evidence owner marker cannot be released: {exc}") from exc


def open_writer(
    evidence_dir: Path,
    origin: Origin,
    script: str,
    wire: str,
    corpus_sha256: str,
    *,
    resume: bool,
) -> EvidenceWriter:
    """Open a fresh destination, or continue a matching sealed cut as a new incarnation.

    A fresh destination must be an empty directory. `resume` requires the same
    identity, a released owner marker, no completion marker and a sealed last
    incarnation whose cut matches the stored prefix; otherwise the writer refuses
    rather than inventing a comparable prefix. Opening never overwrites a complete
    run and never shares a directory with a live writer.
    """
    _require(origin in ("native", "reference"), f"unknown evidence origin {origin!r}")
    _require(script in _SCRIPTS, f"unknown replay script {script!r}")
    _require(wire in _WIRES, f"unknown wire {wire!r}")
    _require(_is_sha256(corpus_sha256), "corpus_sha256 must be 64 hexadecimal characters")

    directory = Path(evidence_dir)
    if resume:
        return _resume_writer(directory, origin, script, wire, corpus_sha256)
    return _fresh_writer(directory, origin, script, wire, corpus_sha256)


def _acquire_owner(directory: Path) -> None:
    lock = directory / LOCK_NAME
    try:
        descriptor = os.open(lock, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    except FileExistsError as exc:
        raise EvidenceError(f"{directory} already has an evidence owner") from exc
    except OSError as exc:
        raise EvidenceError(f"{directory}: cannot claim evidence ownership: {exc}") from exc
    with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
        handle.write(f"pid={os.getpid()}\n")


def _fresh_writer(
    directory: Path, origin: Origin, script: str, wire: str, corpus_sha256: str
) -> EvidenceWriter:
    if directory.exists():
        _require(directory.is_dir(), f"{directory} is not a directory")
        _require(not any(directory.iterdir()),
                 f"{directory} already holds an evidence run; refusing to overwrite")
    else:
        try:
            directory.mkdir(parents=True)
        except OSError as exc:
            raise EvidenceError(f"{directory}: cannot create evidence directory: {exc}") from exc
    _acquire_owner(directory)
    writer: EvidenceWriter | None = None
    try:
        (directory / incarnation_dir_name(1)).mkdir()
        writer = EvidenceWriter(
            evidence_dir=directory,
            origin=origin,
            script=script,
            wire=wire,
            corpus_sha256=corpus_sha256,
            incarnation=1,
            counts={},
        )
        writer._write_header({}, complete=False, incarnations=1)
    except (OSError, EvidenceError) as exc:
        if writer is not None:
            writer._close_streams(sync=False)
        for path in list(directory.iterdir()):
            if path.is_dir():
                for item in list(path.iterdir()):
                    item.unlink(missing_ok=True)
                path.rmdir()
            else:
                path.unlink(missing_ok=True)
        raise EvidenceError(f"{directory}: cannot open fresh evidence: {exc}") from exc
    return writer


def _resume_writer(
    directory: Path, origin: Origin, script: str, wire: str, corpus_sha256: str
) -> EvidenceWriter:
    _require(directory.is_dir(), f"{directory} holds no evidence run to resume")
    header = parse_pairs(read_text(directory / HEADER_NAME, "evidence header"), "evidence header")
    _require(header.get(FORMAT_KEY) == FORMAT, "evidence header has an unknown format version")
    _require(header.get("origin") == origin, "evidence origin does not match this resume")
    _require(header.get("script") == script, "evidence script does not match this resume")
    _require(header.get("wire") == wire, "evidence wire does not match this resume")
    _require(header.get("corpus_sha256") == corpus_sha256,
             "evidence corpus digest does not match this resume")
    _require(header.get(COMPLETE_KEY) == "false", "a complete evidence run cannot be resumed")
    _require(not (directory / LOCK_NAME).exists(), "another writer still owns this evidence")

    try:
        incarnations = int(header.get(INCARNATIONS_KEY, ""))
    except ValueError as exc:
        raise EvidenceError("evidence header has no valid incarnation count") from exc
    _require(incarnations >= 1, "evidence header has no valid incarnation count")

    counts: dict[tuple[int, str], int] = {}
    for incarnation in range(1, incarnations + 1):
        run_directory = directory / incarnation_dir_name(incarnation)
        _require(run_directory.is_dir(), f"incarnation {incarnation} has no evidence directory")
        sealed = _read_cut(run_directory, incarnation)
        for lane in LANES:
            stored = count_records(run_directory / lane_file_name(lane))
            _require(stored == sealed[lane],
                     f"incarnation {incarnation} {lane} lane has {stored} records but its sealed "
                     f"cut holds {sealed[lane]}; the unsealed tail cannot be resumed")
            counts[(incarnation, lane)] = stored

    for extra in sorted(directory.iterdir()):
        if not extra.is_dir() or not extra.name.startswith("inc-"):
            continue
        try:
            ordinal_value = int(extra.name.removeprefix("inc-"))
        except ValueError:
            raise EvidenceError(f"{directory.name}: unexpected directory {extra.name}") from None
        if ordinal_value <= incarnations:
            continue
        _require(not any(extra.iterdir()),
                 f"{extra.name} holds records outside the recorded incarnations")

    incarnation = incarnations + 1
    _acquire_owner(directory)
    writer = None
    try:
        (directory / incarnation_dir_name(incarnation)).mkdir()
        writer = EvidenceWriter(
            evidence_dir=directory,
            origin=origin,
            script=script,
            wire=wire,
            corpus_sha256=corpus_sha256,
            incarnation=incarnation,
            counts=counts,
        )
        (directory / ABORT_NAME).unlink(missing_ok=True)
        writer._write_header(counts, complete=False, incarnations=incarnation)
    except (OSError, EvidenceError) as exc:
        if writer is not None:
            writer._close_streams(sync=False)
            for item in list((directory / incarnation_dir_name(incarnation)).iterdir()):
                item.unlink(missing_ok=True)
            (directory / incarnation_dir_name(incarnation)).rmdir()
        (directory / LOCK_NAME).unlink(missing_ok=True)
        raise EvidenceError(f"{directory}: cannot resume evidence: {exc}") from exc
    return writer


def _read_cut(run_directory: Path, incarnation: int) -> dict[str, int]:
    path = run_directory / CUT_NAME
    _require(path.exists(), f"incarnation {incarnation} has no sealed restart cut; refusing resume")
    cut = parse_pairs(read_text(path, "restart cut"), "restart cut")
    _require(cut.get(FORMAT_KEY) == FORMAT, "restart cut has an unknown format version")
    sealed: dict[str, int] = {}
    for lane in LANES:
        try:
            sealed[lane] = int(cut[f"{CUT_COUNT_PREFIX}.{lane}"])
        except (KeyError, ValueError) as exc:
            raise EvidenceError(f"restart cut has no valid {lane} prefix") from exc
    return sealed
