"""Verifier-owned independent model of the offline fixture package.

Nothing here imports the module under test or its authoring tool: the committed
bytes are parsed, re-encoded and checked against the frozen contract
(``experiments/native_core/contracts/pal_native_corpus.pyi`` and the corpus
declarations in ``experiments/native_core/include/pal_native/python_edge.hpp``).
``static_problems`` therefore reports a producer defect rather than a
disagreement with the producer's own helpers.
"""

from __future__ import annotations

import base64
import binascii
import hashlib
import json
import re
import sys
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[3]
CORPUS_DIR = REPO_ROOT / "experiments" / "native_core" / "corpus"
PACKAGES = CORPUS_DIR / "packages"
NATIVE_INCLUDE = REPO_ROOT / "experiments" / "native_core" / "include"
CONTRACT_STUB = REPO_ROOT / "experiments" / "native_core" / "contracts" / "pal_native_corpus.pyi"
PUBLIC_HEADER = NATIVE_INCLUDE / "pal_native" / "python_edge.hpp"

MAGIC = "#pal-native-corpus/1"
FORMAT_VERSION = 1
STREAMS = (
    "ingress", "tool_schemas", "provider_frames",
    "tool_responses", "transport_responses", "schedule",
)
# Exact contract spellings (ReplayName / WireName / GateName / FaultName).
REPLAYS = (
    "ordinary", "priority_and_barriers", "stale_teardown", "stop_before_accept",
    "stop_after_accept", "restart", "revoked_tool", "outbox_rejection",
    "remote_failure", "transport_loss", "long_history",
)
WIRES = ("openai_completion", "anthropic_messages")
GATES = (
    "model_stream_open", "first_tool_in_flight", "accepted_round_saved", "delivery_pending",
)
FAULTS = (
    "schema", "stale", "unavailable", "revoked", "cancelled", "outbox_rejected",
    "closure_pending", "transport", "unsupported",
)
SITES = (
    "authority_check", "tool_after_issue", "outbox_before_accept", "remote_delivery",
    "memory_close", "close_checkpoint", "close_receipt",
)
# Contract-stated endpoint stages for the fault kinds the corpus scripts.
FAULT_SITES = {
    "revoked": {"authority_check"},
    "outbox_rejected": {"outbox_before_accept"},
    "transport": {"tool_after_issue"},
}
# Scripts whose accepted batches must publish one offline handler output per call.
ALL_CALLS_ANSWERED = (
    "ordinary", "priority_and_barriers", "stale_teardown", "stop_after_accept",
    "restart", "long_history",
)
# Scripts whose control action never lets an authorized body run.
NO_TOOL_RESULTS = ("stop_before_accept", "transport_loss", "revoked_tool")
# Scripts that never reach a local acceptance, so no reply slot may exist.
NO_TRANSPORT_SLOTS = ("stop_before_accept", "transport_loss", "outbox_rejection")
# Scripts whose scripted action is a control action fired at a Gate.
NEEDS_SCHEDULE = (
    "priority_and_barriers", "stale_teardown", "stop_before_accept", "stop_after_accept",
    "restart", "revoked_tool", "outbox_rejection", "transport_loss",
)

HEADER_KEYS = ("format", "script", "wire", "streams")
KEY_ORDER = {
    "ingress": ("message_id", "text", "binding"),
    "tool_schemas": ("name", "description", "input_schema"),
    "provider_frames": ("incarnation", "request", "frame", "payload", "last"),
}
TOOL_RETURN_KEYS = ("incarnation", "call_id", "outcome", "value")
TOOL_ERROR_KEYS = ("incarnation", "call_id", "outcome", "error_code", "message")
DELIVERED_KEYS = ("incarnation", "reply_id", "outcome")
FAILURE_KEYS = ("incarnation", "reply_id", "outcome", "diagnostic")
STEP_KEYS = ("incarnation", "boundary", "occurrence", "stimulus", "fault")
FAULT_STEP_KEYS = STEP_KEYS + ("site", "visit")

REPLY_ID = re.compile(r"reply:[1-9][0-9]*")
DIGEST = re.compile(r"[0-9a-f]{64}")

SELECTIONS = [(script, wire) for script in REPLAYS for wire in WIRES]


class Malformed(ValueError):
    """The verifier's own parse of a package failed."""


def reader():
    """Import the module under test through the documented consumer path."""
    if str(CORPUS_DIR) not in sys.path:
        sys.path.insert(0, str(CORPUS_DIR))
    import pal_native_corpus  # noqa: PLC0415 - deliberate late import

    return pal_native_corpus


def failures() -> Any:
    """Exception type the reader must raise for malformed input."""
    return reader().FixtureError


def digest_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def digest_of(path: Path) -> str:
    return digest_bytes(path.read_bytes())


def package_path(script: str, wire: str) -> Path:
    hits = sorted(PACKAGES.glob(f"{script}.{wire}.*.palcorpus"))
    assert len(hits) == 1, f"{script}/{wire}: expected exactly one package, found {hits}"
    return hits[0]


def open_committed(script: str, wire: str):
    path = package_path(script, wire)
    return reader().open_fixture(path, script, wire, digest_of(path))


def stream_records(script: str, wire: str, stream: str) -> list[dict[str, Any]]:
    view = open_committed(script, wire)
    try:
        return list(view.records(stream))
    finally:
        view.close()


# ------------------------------------------------------------------ parsing ---

def _no_duplicates(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    keys = [key for key, _ in pairs]
    if len(set(keys)) != len(keys):
        raise Malformed(f"duplicate JSON member in {keys!r}")
    return dict(pairs)


def _load(body: str, where: str) -> Any:
    try:
        return json.loads(body, object_pairs_hook=_no_duplicates)
    except ValueError as exc:
        raise Malformed(f"{where}: malformed JSON: {exc}") from exc


def parse_package(path: Path) -> tuple[dict[str, Any], list[tuple[str, dict[str, Any]]]]:
    raw = path.read_bytes()
    if not raw.endswith(b"\n"):
        raise Malformed(f"{path}: package does not end with LF")
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise Malformed(f"{path}: not UTF-8: {exc}") from exc
    lines = text.split("\n")[:-1]
    if not lines:
        raise Malformed(f"{path}: empty package")
    tag, tab, body = lines[0].partition("\t")
    if not tab:
        raise Malformed(f"{path}: header has no TAB separator")
    if tag != MAGIC:
        raise Malformed(f"{path}: header magic {tag!r} is not {MAGIC!r}")
    header = _load(body, f"{path}: header")
    records: list[tuple[str, dict[str, Any]]] = []
    for number, line in enumerate(lines[1:], start=2):
        tag, tab, body = line.partition("\t")
        if not tab:
            raise Malformed(f"{path}: line {number}: no TAB separator")
        if "\t" in body:
            raise Malformed(f"{path}: line {number}: raw TAB inside the record body")
        if tag not in STREAMS:
            raise Malformed(f"{path}: line {number}: unknown stream tag {tag!r}")
        record = _load(body, f"{path}: line {number}")
        records.append((tag, record))
    return header, records


# ----------------------------------------------------------------- encoding ---

def _dumps(value: Any) -> str:
    return json.dumps(value, ensure_ascii=True, allow_nan=False, separators=(",", ":"))


dumps = _dumps


def encode_package(script: str, wire: str, records: list[tuple[str, dict[str, Any]]]) -> bytes:
    header = {"format": FORMAT_VERSION, "script": script, "wire": wire, "streams": list(STREAMS)}
    lines = [MAGIC + "\t" + _dumps(header)]
    lines.extend(tag + "\t" + _dumps(record) for tag, record in records)
    return ("\n".join(lines) + "\n").encode("utf-8")


def write_package(
    directory: Path,
    script: str,
    wire: str,
    records: list[tuple[str, dict[str, Any]]],
    *,
    declared_digest: str | None = None,
    data: bytes | None = None,
) -> tuple[Path, str]:
    """Write one package under its content-addressed name; return path and digest."""
    payload = encode_package(script, wire, records) if data is None else data
    digest = digest_bytes(payload)
    name = f"{script}.{wire}.{declared_digest or digest}.palcorpus"
    path = directory / name
    path.write_bytes(payload)
    return path, digest


# ----------------------------------------------------------------- the data ---

def decode_hex(text: str) -> str:
    return bytes.fromhex(text).decode("utf-8")


def parse_ingress_output(stdout: str) -> list[tuple[str, str, str]]:
    """Decode the probe's hex-encoded (message_id, text, binding) envelope list."""
    rows: list[tuple[str, str, str]] = []
    for line in stdout.splitlines():
        if line == "end":
            continue
        index, message_id, text, binding = line.split("\t")
        assert index == str(len(rows)), f"probe index {index} is not {len(rows)}"
        rows.append((decode_hex(message_id), decode_hex(text), decode_hex(binding)))
    return rows


def frame_tool_calls(wire: str, payload: Any) -> list[tuple[str, str | None]]:
    """Exact nonempty call ids (and tool names) a declarative frame group declares."""
    if not isinstance(payload, dict):
        return []
    found: list[tuple[str, str | None]] = []
    if wire == "openai_completion":
        for choice in payload.get("choices") or ():
            delta = choice.get("delta") if isinstance(choice, dict) else None
            for call in (delta or {}).get("tool_calls") or ():
                call_id = call.get("id") if isinstance(call, dict) else None
                if isinstance(call_id, str) and call_id:
                    found.append((call_id, (call.get("function") or {}).get("name")))
    elif wire == "anthropic_messages":
        if payload.get("type") == "content_block_start":
            block = payload.get("content_block") or {}
            if block.get("type") == "tool_use" and isinstance(block.get("id"), str) and block["id"]:
                found.append((block["id"], block.get("name")))
    return found


def is_ordinal(value: Any) -> bool:
    return type(value) is int and value >= 1


def static_problems(script: str, wire: str) -> list[str]:
    """Every statically checkable contract invariant of one committed selection."""
    path = package_path(script, wire)
    try:
        header, records = parse_package(path)
    except Malformed as exc:
        return [f"{path.name}: {exc}"]
    return contract_problems(script, wire, header, records)


def contract_problems(
    script: str, wire: str, header: dict[str, Any], records: list[tuple[str, dict[str, Any]]]
) -> list[str]:
    """The same invariants over any header/records pair (used as a self-control)."""
    problems: list[str] = []

    if tuple(header) != HEADER_KEYS:
        problems.append(f"header members {tuple(header)!r} are not {HEADER_KEYS!r}")
    if header.get("format") != FORMAT_VERSION or type(header.get("format")) is not int:
        problems.append(f"header format {header.get('format')!r} is not {FORMAT_VERSION}")
    if header.get("script") != script or header.get("wire") != wire:
        problems.append(f"header selection {header.get('script')!r}/{header.get('wire')!r} is not {script}/{wire}")
    if list(header.get("streams") or ()) != list(STREAMS):
        problems.append(f"header streams {header.get('streams')!r} are not the six declared streams")

    # Grouping: the six streams appear once, in canonical order.
    rank = -1
    counts = dict.fromkeys(STREAMS, 0)
    for tag, _ in records:
        index = STREAMS.index(tag)
        if index < rank:
            problems.append(f"stream {tag!r} is not grouped in {STREAMS!r} order")
        rank = index
        counts[tag] += 1
    for stream in ("ingress", "tool_schemas", "provider_frames"):
        if counts[stream] == 0:
            problems.append(f"no {stream} records")

    problems.extend(_ingress_problems(records))
    problems.extend(_schema_problems(records))
    problems.extend(_frame_problems(wire, records))
    problems.extend(_tool_response_problems(script, wire, records))
    problems.extend(_transport_problems(script, records))
    problems.extend(_schedule_problems(script, records))
    problems.extend(_scenario_program_problems(script, records))
    return problems


def _ingress_problems(records: list[tuple[str, dict[str, Any]]]) -> list[str]:
    problems: list[str] = []
    seen: set[str] = set()
    for tag, record in records:
        if tag != "ingress":
            continue
        if tuple(record) != KEY_ORDER["ingress"]:
            problems.append(f"ingress members {tuple(record)!r} are not {KEY_ORDER['ingress']!r}")
            continue
        for key in KEY_ORDER["ingress"]:
            value = record[key]
            if not isinstance(value, str) or not value.strip():
                problems.append(f"ingress {key} must be a non-empty string, got {value!r}")
        message_id = record.get("message_id")
        if isinstance(message_id, str):
            if message_id in seen:
                problems.append(f"duplicate ingress message_id {message_id!r}")
            seen.add(message_id)
    return problems


def _schema_problems(records: list[tuple[str, dict[str, Any]]]) -> list[str]:
    problems: list[str] = []
    names: set[str] = set()
    for tag, record in records:
        if tag != "tool_schemas":
            continue
        if tuple(record) != KEY_ORDER["tool_schemas"]:
            problems.append(f"tool schema members {tuple(record)!r} are not {KEY_ORDER['tool_schemas']!r}")
            continue
        if not isinstance(record["name"], str) or not record["name"].strip():
            problems.append(f"tool schema name {record['name']!r} is not a non-empty string")
        elif record["name"] in names:
            problems.append(f"duplicate tool name {record['name']!r}")
        else:
            names.add(record["name"])
        if not isinstance(record["description"], str):
            problems.append(f"tool schema description {record['description']!r} is not a string")
        if not isinstance(record["input_schema"], dict):
            problems.append(f"tool schema input_schema {record['input_schema']!r} is not an object")
    return problems


def _frame_problems(wire: str, records: list[tuple[str, dict[str, Any]]]) -> list[str]:
    problems: list[str] = []
    groups: dict[tuple[int, int], list[dict[str, Any]]] = {}
    order: list[tuple[int, int]] = []
    for tag, record in records:
        if tag != "provider_frames":
            continue
        if tuple(record) != KEY_ORDER["provider_frames"]:
            problems.append(f"frame members {tuple(record)!r} are not {KEY_ORDER['provider_frames']!r}")
            continue
        for key in ("incarnation", "request", "frame"):
            if not is_ordinal(record[key]):
                problems.append(f"frame {key} {record[key]!r} is not a positive integer")
        if type(record["last"]) is not bool:
            problems.append(f"frame last {record['last']!r} is not a boolean")
        payload = record["payload"]
        if not isinstance(payload, dict) or tuple(payload) != ("kind", "value"):
            problems.append(f"frame payload {payload!r} is not a tagged payload")
        else:
            kind, value = payload["kind"], payload["value"]
            if kind == "bytes":
                if not isinstance(value, str):
                    problems.append(f"byte payload value {value!r} is not base64 text")
                else:
                    try:
                        base64.b64decode(value.encode("ascii"), validate=True)
                    except (binascii.Error, UnicodeEncodeError) as exc:
                        problems.append(f"byte payload is not base64: {exc}")
            elif kind != "json":
                problems.append(f"payload tag {kind!r} is not 'bytes' or 'json'")
        if not all(is_ordinal(record.get(key)) for key in ("incarnation", "request")):
            continue
        key = (record["incarnation"], record["request"])
        if key not in groups:
            groups[key] = []
            order.append(key)
        groups[key].append(record)

    # Request ordinals restart at 1 per incarnation and are contiguous; the
    # incarnation sequence starts at 1 without gaps.
    for index, key in enumerate(order):
        if index == 0:
            if key != (1, 1):
                problems.append(f"first request group is {key}, not (1, 1)")
            continue
        previous = order[index - 1]
        want = (previous[0], previous[1] + 1) if key[0] == previous[0] else (previous[0] + 1, 1)
        if key != want:
            problems.append(f"request group {key} does not follow {previous}")

    for key, group in groups.items():
        ordinals = [record["frame"] for record in group]
        if ordinals != list(range(1, len(group) + 1)):
            problems.append(f"request group {key} frame ordinals {ordinals} are not 1..{len(group)}")
        lasts = [record["last"] for record in group]
        if lasts.count(True) != 1 or lasts[-1] is not True:
            problems.append(f"request group {key} last flags {lasts} are not exactly one final last=True")
        calls = []
        for record in group:
            payload = record["payload"]
            if isinstance(payload, dict) and payload.get("kind") == "json":
                calls.extend(frame_tool_calls(wire, payload["value"]))
        ids = [call_id for call_id, _ in calls]
        if len(set(ids)) != len(ids):
            problems.append(f"request group {key} repeats a call id {ids!r}")
    return problems


def _tool_response_problems(script: str, wire: str, records: list[tuple[str, dict[str, Any]]]) -> list[str]:
    problems: list[str] = []
    declared: dict[int, dict[str, str | None]] = {}
    for tag, record in records:
        if tag != "provider_frames":
            continue
        payload = record["payload"]
        if not (isinstance(payload, dict) and payload.get("kind") == "json"):
            continue
        incarnation = record.get("incarnation")
        if not is_ordinal(incarnation):
            continue
        for call_id, name in frame_tool_calls(wire, payload["value"]):
            declared.setdefault(incarnation, {})[call_id] = name
    schema_names = {
        record.get("name") for tag, record in records if tag == "tool_schemas"
    }
    keys: set[tuple[int, str]] = set()
    answered: dict[int, set[str]] = {}
    for tag, record in records:
        if tag != "tool_responses":
            continue
        if not isinstance(record, dict):
            problems.append(f"tool response {record!r} is not an object")
            continue
        outcome = record.get("outcome")
        keys_for = {"return": TOOL_RETURN_KEYS, "error": TOOL_ERROR_KEYS}.get(outcome)
        if keys_for is None:
            problems.append(f"tool response outcome {outcome!r} is not 'return' or 'error'")
            continue
        if tuple(record) != keys_for:
            problems.append(f"tool response members {tuple(record)!r} are not {keys_for!r}")
            continue
        incarnation = record["incarnation"]
        if not is_ordinal(incarnation):
            problems.append(f"tool response incarnation {incarnation!r} is not a positive integer")
            continue
        call_id = record["call_id"]
        if not isinstance(call_id, str) or not call_id.strip():
            problems.append(f"tool response call_id {call_id!r} is not a non-empty string")
            continue
        if outcome == "error":
            for key in ("error_code", "message"):
                if not isinstance(record[key], str) or not record[key].strip():
                    problems.append(f"tool error {key} {record[key]!r} is not a non-empty string")
        if (incarnation, call_id) in keys:
            problems.append(f"duplicate tool response for {(incarnation, call_id)}")
        keys.add((incarnation, call_id))
        if call_id not in declared.get(incarnation, {}):
            problems.append(f"tool response {call_id!r} has no model call in incarnation {incarnation}")
        name = declared.get(incarnation, {}).get(call_id)
        if name is not None and schema_names and name not in schema_names:
            problems.append(f"tool response {call_id!r} answers unpublished tool {name!r}")
        answered.setdefault(incarnation, set()).add(call_id)

    if script in ALL_CALLS_ANSWERED:
        for incarnation, calls in declared.items():
            missing = set(calls) - answered.get(incarnation, set())
            if missing:
                problems.append(
                    f"incarnation {incarnation}: accepted calls {sorted(missing)} have no offline handler output"
                )
    if script in NO_TOOL_RESULTS:
        for incarnation, calls in answered.items():
            if calls:
                problems.append(f"{script}: body ran for {sorted(calls)} although no authorized issue occurs")
    return problems


def _transport_problems(script: str, records: list[tuple[str, dict[str, Any]]]) -> list[str]:
    problems: list[str] = []
    next_slot: dict[int, int] = {}
    previous_incarnation = 0
    rows: list[dict[str, Any]] = []
    for tag, record in records:
        if tag != "transport_responses":
            continue
        rows.append(record)
        if not isinstance(record, dict):
            problems.append(f"transport response {record!r} is not an object")
            continue
        outcome = record.get("outcome")
        if outcome == "delivered":
            keys = DELIVERED_KEYS
        elif outcome in ("failed", "uncertain"):
            keys = FAILURE_KEYS
        else:
            problems.append(f"transport outcome {outcome!r} is not delivered/failed/uncertain")
            continue
        if tuple(record) != keys:
            problems.append(f"transport response members {tuple(record)!r} are not {keys!r}")
            continue
        incarnation = record["incarnation"]
        if not is_ordinal(incarnation):
            problems.append(f"transport incarnation {incarnation!r} is not a positive integer")
            continue
        if incarnation < previous_incarnation:
            problems.append(f"transport incarnation {incarnation} follows {previous_incarnation}")
        previous_incarnation = incarnation
        reply_id = record["reply_id"]
        if not isinstance(reply_id, str) or REPLY_ID.fullmatch(reply_id) is None:
            problems.append(f"reply_id {reply_id!r} is not 'reply:N'")
            continue
        expected = next_slot.get(incarnation, 1)
        if reply_id != f"reply:{expected}":
            problems.append(f"reply slot {reply_id!r} does not follow 'reply:{expected}'")
        next_slot[incarnation] = expected + 1
        if outcome == "delivered":
            if "diagnostic" in record:
                problems.append("a delivered reply carries a failure diagnostic")
        elif not isinstance(record.get("diagnostic"), str) or not record["diagnostic"].strip():
            problems.append(f"{outcome} reply has no non-empty diagnostic")

    if script in NO_TRANSPORT_SLOTS and rows:
        problems.append(f"{script}: reply slots {rows!r} exist although nothing is accepted")
    if script == "remote_failure":
        outcomes = [row.get("outcome") for row in rows]
        if outcomes != ["failed"]:
            problems.append(f"remote_failure transport outcomes {outcomes} are not one failed delivery")
    if script == "restart" and rows:
        problems.append(
            f"restart: reply slots {rows!r} exist although the cut run generates no reply (durable_restore: "
            "clean exit writes the full point without generating)"
        )
    return problems


def _schedule_problems(script: str, records: list[tuple[str, dict[str, Any]]]) -> list[str]:
    problems: list[str] = []
    occurrence: dict[tuple[int, str], int] = {}
    rows: list[dict[str, Any]] = []
    for tag, record in records:
        if tag != "schedule":
            continue
        rows.append(record)
        if not isinstance(record, dict):
            problems.append(f"schedule row {record!r} is not an object")
            continue
        fault = record.get("fault", "\0")
        if fault is None:
            if tuple(record) != STEP_KEYS:
                problems.append(f"rendezvous members {tuple(record)!r} are not {STEP_KEYS!r}")
        elif fault == "\0":
            problems.append("schedule row has no fault member")
        else:
            if tuple(record) != FAULT_STEP_KEYS:
                problems.append(f"fault step members {tuple(record)!r} are not {FAULT_STEP_KEYS!r}")
            if fault not in FAULTS:
                problems.append(f"fault {fault!r} is not a FaultName")
            site = record.get("site")
            if site not in SITES:
                problems.append(f"site {site!r} is not an endpoint site")
            elif fault in FAULT_SITES and site not in FAULT_SITES[fault]:
                problems.append(f"fault {fault!r} is incompatible with site {site!r}")
            if not is_ordinal(record.get("visit")):
                problems.append(f"fault step visit {record.get('visit')!r} is not a positive integer")
        if not is_ordinal(record.get("incarnation")):
            problems.append(f"schedule incarnation {record.get('incarnation')!r} is not a positive integer")
            continue
        if record.get("boundary") not in GATES:
            problems.append(f"gate {record.get('boundary')!r} is not a GateName")
            continue
        if not is_ordinal(record.get("occurrence")):
            problems.append(f"schedule occurrence {record.get('occurrence')!r} is not a positive integer")
            continue
        if record.get("stimulus") != script:
            problems.append(f"stimulus {record.get('stimulus')!r} is not the selected script {script!r}")
        key = (record["incarnation"], record["boundary"])
        previous = occurrence.get(key)
        if previous is not None and record["occurrence"] < previous:
            problems.append(f"occurrence {record['occurrence']} precedes {previous} for {key}")
        occurrence[key] = record["occurrence"]

    if script in NEEDS_SCHEDULE and not rows:
        problems.append(f"{script}: no Gate row fires the scripted control action")
    if script == "stop_after_accept":
        if len(rows) < 2:
            problems.append("stop_after_accept does not script the repeated interrupt at one held Gate")
        if any(row.get("boundary") != "first_tool_in_flight" for row in rows if isinstance(row, dict)):
            problems.append("stop_after_accept interrupts outside the first tool in flight")
    if script in ("revoked_tool", "outbox_rejection", "transport_loss"):
        faults = {(row.get("fault"), row.get("site")) for row in rows if isinstance(row, dict)}
        if len(faults) != 1:
            problems.append(f"{script} arms {faults} instead of exactly one fault step")
    return problems


def _scenario_program_problems(script: str, records: list[tuple[str, dict[str, Any]]]) -> list[str]:
    """The rows each shared program needs for its bound scenario.

    restart = interrupted_restart ("stop ... at durable round boundary before
    normal closure"; "clean exit writes full point without generating"),
    priority_and_barriers/stale_teardown = lease_races ("post the interjection
    while the first tool is held; observe post-batch merge and original reply
    route"; "hold its first model stream ... stale rejection, successor ownership
    and joined history").
    """
    problems: list[str] = []

    def rows(stream: str) -> list[dict[str, Any]]:
        return [record for tag, record in records if tag == stream]

    def gates() -> list[tuple[Any, Any, Any]]:
        return [(row.get("boundary"), row.get("occurrence"), row.get("fault")) for row in rows("schedule")]

    groups = sorted({(row.get("incarnation"), row.get("request")) for row in rows("provider_frames")})
    replies = [(row.get("incarnation"), row.get("reply_id"), row.get("outcome")) for row in rows("transport_responses")]

    if script == "restart":
        if groups != [(1, 1)]:
            problems.append(f"restart request groups {groups} are not the single cut group (1, 1)")
        if replies:
            problems.append(f"restart carries reply slots {replies} although the cut run generates no reply")
        incarnations = {row.get("incarnation") for row in rows("tool_responses") + rows("schedule")}
        if incarnations - {1}:
            problems.append(f"restart carries restored-incarnation rows {sorted(incarnations)}")
        if gates() != [("accepted_round_saved", 1, None)]:
            problems.append(f"restart gates {gates()} are not the one accepted_round_saved cut")
        if len(rows("tool_responses")) != 2:
            problems.append(
                f"restart records {len(rows('tool_responses'))} tool bodies, not the admitted two-call round"
            )
    elif script == "priority_and_barriers":
        if len(rows("ingress")) < 2:
            problems.append("priority_and_barriers has no queued chat interjection to merge")
        if len(groups) != 2:
            problems.append(f"priority_and_barriers request groups {groups} are not opening+post-batch continuation")
        if [reply for _, reply, _ in replies] != ["reply:1"] or any(outcome != "delivered" for _, _, outcome in replies):
            problems.append(
                f"priority_and_barriers reply slots {replies} are not the one terminal reply of the opening "
                "binding (a second slot means a second opening)"
            )
        if gates() != [("first_tool_in_flight", 1, None)]:
            problems.append(f"priority_and_barriers gates {gates()} are not the held first tool in flight")
    elif script == "stale_teardown":
        if len(rows("ingress")) < 2:
            problems.append("stale_teardown has no successor turn to admit")
        if len(groups) != 3:
            problems.append(f"stale_teardown request groups {groups} are not first lease + successor")
        if [reply for _, reply, _ in replies] != ["reply:1", "reply:2"]:
            problems.append(f"stale_teardown reply slots {replies} are not the finished first lease and successor")
        if any(outcome != "delivered" for _, _, outcome in replies):
            problems.append(f"stale_teardown joins history with a non-delivered reply: {replies}")
        if [row for row in gates() if row[0] == "model_stream_open"] != [("model_stream_open", 3, None)]:
            problems.append(
                f"stale_teardown gates {gates()} do not hold one successor model stream "
                "(occurrence 1 + the first turn's two sends)"
            )
    return problems
