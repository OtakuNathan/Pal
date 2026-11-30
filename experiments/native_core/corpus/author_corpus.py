"""Deterministic authoring of the immutable offline fixture packages.

Build tool, not a runtime generator: it writes one package per (Replay, Wire)
selection into ``packages/`` under a content-addressed file name, so a selection
resolves from the package directory without a mutable index and without a second
generator. ``--check`` proves the committed bytes still match this source.

Run ``python author_corpus.py --write`` to (re)author, or import
``encode_package``/``build_records`` to build a synthetic package elsewhere.
"""

from __future__ import annotations

import argparse
import dataclasses
import hashlib
import json
import sys
from pathlib import Path
from typing import Any, Final

sys.path.insert(0, str(Path(__file__).resolve().parent))

import pal_native_corpus as corpus  # noqa: E402  (same-directory module by design)

PACKAGE_SUFFIX: Final[str] = ".palcorpus"
DEFAULT_PACKAGES: Final[Path] = Path(__file__).resolve().parent / "packages"
CHUNK_CREATED: Final[int] = 1790000000
CHAT_MODEL: Final[str] = "gpt-4o-mini"
MESSAGES_MODEL: Final[str] = "claude-3-5-sonnet"

# Published tool order; every package exposes the same neutral definitions.
TOOLS: Final[tuple[tuple[str, str, dict[str, Any]], ...]] = (
    (
        "note_read",
        "Read one stored note by name.",
        {
            "type": "object",
            "properties": {"name": {"type": "string", "description": "Note name."}},
            "required": ["name"],
            "additionalProperties": False,
        },
    ),
    (
        "note_list",
        "List the stored note names in order.",
        {"type": "object", "properties": {}, "additionalProperties": False},
    ),
    (
        "metric_record",
        "Record one labeled measurement.",
        {
            "type": "object",
            "properties": {"label": {"type": "string"}, "value": {"type": "number"}},
            "required": ["label", "value"],
            "additionalProperties": False,
        },
    ),
)


@dataclasses.dataclass(frozen=True)
class Call:
    """One model tool call; ``respond`` publishes an offline handler output."""

    tool: str
    arguments: dict[str, Any]
    respond: bool = True


@dataclasses.dataclass(frozen=True)
class Request:
    """One actual offline model send: assistant text followed by tool calls."""

    text: str
    calls: tuple[Call, ...] = ()


@dataclasses.dataclass(frozen=True)
class Rendezvous:
    """Hold the named Gate occurrence; the driver injects no fault."""

    gate: str
    occurrence: int


@dataclasses.dataclass(frozen=True)
class FaultStep:
    """Arm one failure at the named endpoint stage of the selected run."""

    gate: str
    occurrence: int
    fault: str
    site: str
    visit: int


@dataclasses.dataclass(frozen=True)
class Delivery:
    """One scripted offline transport outcome for the Nth accepted reply."""

    reply: int
    outcome: str
    diagnostic: str = ""


@dataclasses.dataclass(frozen=True)
class Plan:
    ingress: tuple[tuple[str, str, str], ...]
    incarnations: tuple[tuple[Request, ...], ...]
    deliveries: tuple[tuple[int, Delivery], ...] = ()
    schedule: tuple[tuple[int, Rendezvous | FaultStep], ...] = ()


def _long_history(rounds: int = 32) -> Plan:
    requests = tuple(
        Request(
            f"Round {number}: reading note n{number} and recording the round metric.",
            (
                Call("note_read", {"name": f"n{number}"}),
                Call("metric_record", {"label": f"round-{number}", "value": number}),
            ),
        )
        for number in range(1, rounds + 1)
    )
    return Plan(
        ingress=(("msg:1", "Work through the incident rounds and report the final tally.", "binding:1"),),
        incarnations=(requests + (Request(f"All {rounds} rounds are recorded; the final tally is {rounds}."),),),
        deliveries=((1, Delivery(1, "delivered")),),
    )


PLANS: Final[dict[str, Plan]] = {
    "ordinary": Plan(
        ingress=(("msg:1", "Please read the alpha and beta notes and summarize them.", "binding:1"),),
        incarnations=(
            (
                Request("I will read both notes first.", (Call("note_read", {"name": "alpha"}), Call("note_read", {"name": "beta"}))),
                Request("Alpha lists the release checklist; beta lists the two open risks."),
            ),
        ),
        deliveries=((1, Delivery(1, "delivered")),),
    ),
    "priority_and_barriers": Plan(
        ingress=(
            ("msg:1", "List the notes we have.", "binding:1"),
            ("msg:2", "Also tell me the release status.", "binding:2"),
        ),
        incarnations=(
            (
                Request("Looking up the note list.", (Call("note_list", {}),)),
                # ingress[1] is merged at the post-batch safe point of this same
                # turn: one terminal reply, no second opening or reply slot.
                Request("There are three notes: alpha, beta and gamma, and the release is on schedule."),
            ),
        ),
        deliveries=((1, Delivery(1, "delivered")),),
        schedule=((1, Rendezvous("first_tool_in_flight", 1)),),
    ),
    "stale_teardown": Plan(
        ingress=(
            ("msg:1", "Read alpha and beta.", "binding:1"),
            ("msg:2", "Now summarize gamma.", "binding:2"),
        ),
        incarnations=(
            (
                # The first lease finishes normally: two model sends, one reply.
                Request("Reading both notes.", (Call("note_read", {"name": "alpha"}), Call("note_read", {"name": "beta"}))),
                Request("Alpha and beta agree on the release checklist."),
                # The successor's first send, held at model_stream_open.
                Request("Gamma is the contract checklist without open risks."),
            ),
        ),
        deliveries=((1, Delivery(1, "delivered")), (1, Delivery(2, "delivered"))),
        # One plus the first turn's model-send count (two sends).
        schedule=((1, Rendezvous("model_stream_open", 3)),),
    ),
    "stop_before_accept": Plan(
        ingress=(("msg:1", "Read alpha and beta, then summarize.", "binding:1"),),
        incarnations=(
            # Interrupted before acceptance: the draft is discarded, no body runs.
            (Request("Reading both notes.", (Call("note_read", {"name": "alpha"}, respond=False),
                                            Call("note_read", {"name": "beta"}, respond=False))),),
        ),
        schedule=((1, Rendezvous("model_stream_open", 1)),),
    ),
    "stop_after_accept": Plan(
        ingress=(("msg:1", "Read alpha and beta, then summarize.", "binding:1"),),
        incarnations=(
            (Request("Reading both notes.", (Call("note_read", {"name": "alpha"}), Call("note_read", {"name": "beta"}))),),
        ),
        # Repeated stop at one held Gate: distinct rows, both fired in order.
        schedule=(
            (1, Rendezvous("first_tool_in_flight", 1)),
            (1, Rendezvous("first_tool_in_flight", 1)),
        ),
    ),
    "restart": Plan(
        ingress=(("msg:1", "Read alpha and beta, then answer.", "binding:1"),),
        incarnations=(
            # The cut is accepted_round_saved: the admitted turn's first request
            # group and its ordered tool bodies, before a continuation send or
            # terminal reply. Incarnation 2 is restore-only and carries no rows.
            (Request("Reading both notes.", (Call("note_read", {"name": "alpha"}), Call("note_read", {"name": "beta"}))),),
        ),
        schedule=((1, Rendezvous("accepted_round_saved", 1)),),
    ),
    "revoked_tool": Plan(
        ingress=(("msg:1", "Record the metric release=3.", "binding:1"),),
        incarnations=(
            (
                # Revoked before the real authority check: the body never runs.
                Request("Recording the release metric.", (Call("metric_record", {"label": "release", "value": 3}, respond=False),)),
                Request("The metric tool is no longer available, so nothing was recorded."),
            ),
        ),
        deliveries=((1, Delivery(1, "delivered")),),
        schedule=((1, FaultStep("first_tool_in_flight", 1, "revoked", "authority_check", 1)),),
    ),
    "outbox_rejection": Plan(
        ingress=(("msg:1", "Say hello.", "binding:1"),),
        incarnations=((Request("Hello from the offline replay."),),),
        schedule=((1, FaultStep("delivery_pending", 1, "outbox_rejected", "outbox_before_accept", 1)),),
    ),
    "remote_failure": Plan(
        ingress=(("msg:1", "Say hello.", "binding:1"),),
        incarnations=((Request("Hello from the offline replay."),),),
        # Accepted locally, refused by the offline transport: no local change.
        deliveries=((1, Delivery(1, "failed", "offline transport returned 503 for the delivery")),),
    ),
    "transport_loss": Plan(
        ingress=(("msg:1", "Read alpha and beta, then summarize.", "binding:1"),),
        incarnations=(
            # The confirmation is lost after issue: no offline result is published.
            (Request("Reading both notes.", (Call("note_read", {"name": "alpha"}, respond=False),
                                            Call("note_read", {"name": "beta"}, respond=False))),),
        ),
        schedule=((1, FaultStep("first_tool_in_flight", 1, "transport", "tool_after_issue", 1)),),
    ),
    "long_history": _long_history(),
}


def _call_id(wire: str, number: int) -> str:
    if wire == "openai_completion":
        return f"call_{number}"
    if wire == "anthropic_messages":
        return f"toolu_{number:02d}"
    raise ValueError(f"unknown wire {wire!r}")


def _handler_value(call: Call) -> Any:
    """Offline handler output, never an L1 result fabricated by a reader."""
    if call.tool == "note_read":
        name = call.arguments["name"]
        return {"name": name, "body": f"offline note {name}"}
    if call.tool == "note_list":
        return {"names": ["alpha", "beta", "gamma"]}
    if call.tool == "metric_record":
        return {"recorded": True, "label": call.arguments["label"], "value": call.arguments["value"]}
    raise ValueError(f"no offline handler for tool {call.tool!r}")


def _openai_frames(incarnation: int, request: int, spec: Request, calls: list[tuple[str, Call]]) -> list[dict[str, Any]]:
    chunk_id = f"chatcmpl-{incarnation}-{request}"

    def chunk(delta: dict[str, Any], finish_reason: str | None) -> dict[str, Any]:
        return {
            "id": chunk_id,
            "object": "chat.completion.chunk",
            "created": CHUNK_CREATED,
            "model": CHAT_MODEL,
            "choices": [{"index": 0, "delta": delta, "finish_reason": finish_reason}],
        }

    frames = [chunk({"role": "assistant", "content": ""}, None)]
    if spec.text:
        frames.append(chunk({"content": spec.text}, None))
    for index, (call_id, call) in enumerate(calls):
        frames.append(
            chunk(
                {"tool_calls": [{"index": index, "id": call_id, "type": "function",
                                 "function": {"name": call.tool, "arguments": ""}}]},
                None,
            )
        )
        frames.append(
            chunk({"tool_calls": [{"index": index, "function": {"arguments": _arguments_json(call)}}]}, None)
        )
    frames.append(chunk({}, "tool_calls" if calls else "stop"))
    return frames


def _anthropic_frames(incarnation: int, request: int, spec: Request, calls: list[tuple[str, Call]]) -> list[dict[str, Any]]:
    frames: list[dict[str, Any]] = [
        {
            "type": "message_start",
            "message": {
                "id": f"msg_{incarnation:02d}{request:02d}",
                "type": "message",
                "role": "assistant",
                "model": MESSAGES_MODEL,
                "content": [],
                "stop_reason": None,
                "stop_sequence": None,
                "usage": {"input_tokens": 41, "output_tokens": 1},
            },
        }
    ]
    if spec.text:
        frames.append({"type": "content_block_start", "index": 0, "content_block": {"type": "text", "text": ""}})
        frames.append({"type": "content_block_delta", "index": 0, "delta": {"type": "text_delta", "text": spec.text}})
        frames.append({"type": "content_block_stop", "index": 0})
    for offset, (call_id, call) in enumerate(calls):
        index = offset + 1
        frames.append(
            {
                "type": "content_block_start",
                "index": index,
                "content_block": {"type": "tool_use", "id": call_id, "name": call.tool, "input": {}},
            }
        )
        frames.append(
            {
                "type": "content_block_delta",
                "index": index,
                "delta": {"type": "input_json_delta", "partial_json": _arguments_json(call)},
            }
        )
        frames.append({"type": "content_block_stop", "index": index})
    frames.append(
        {
            "type": "message_delta",
            "delta": {"stop_reason": "tool_use" if calls else "end_turn", "stop_sequence": None},
            "usage": {"output_tokens": 12 + 9 * len(calls)},
        }
    )
    frames.append({"type": "message_stop"})
    return frames


def _arguments_json(call: Call) -> str:
    return json.dumps(call.arguments, ensure_ascii=False, allow_nan=False, separators=(",", ":"))


_FRAME_BUILDERS = {
    "openai_completion": _openai_frames,
    "anthropic_messages": _anthropic_frames,
}


def build_records(script: str, wire: str) -> list[tuple[str, dict[str, Any]]]:
    """Compose the ordered stored records of one (script, wire) package."""
    plan = PLANS[script]
    build_frames = _FRAME_BUILDERS[wire]
    records: list[tuple[str, dict[str, Any]]] = []
    for message_id, text, binding in plan.ingress:
        records.append(("ingress", {"message_id": message_id, "text": text, "binding": binding}))
    for name, description, schema in TOOLS:
        records.append(("tool_schemas", {"name": name, "description": description, "input_schema": schema}))
    responses: list[dict[str, Any]] = []
    for incarnation, requests in enumerate(plan.incarnations, start=1):
        issued = 0
        for request, spec in enumerate(requests, start=1):
            calls: list[tuple[str, Call]] = []
            for call in spec.calls:
                issued += 1
                calls.append((_call_id(wire, issued), call))
            frames = build_frames(incarnation, request, spec, calls)
            for number, payload in enumerate(frames, start=1):
                records.append(
                    (
                        "provider_frames",
                        {
                            "incarnation": incarnation,
                            "request": request,
                            "frame": number,
                            "payload": {"kind": "json", "value": payload},
                            "last": number == len(frames),
                        },
                    )
                )
            for call_id, call in calls:
                if call.respond:
                    responses.append(
                        {"incarnation": incarnation, "call_id": call_id, "outcome": "return", "value": _handler_value(call)}
                    )
    for response in responses:
        records.append(("tool_responses", response))
    for incarnation, delivery in plan.deliveries:
        record: dict[str, Any] = {
            "incarnation": incarnation,
            "reply_id": f"reply:{delivery.reply}",
            "outcome": delivery.outcome,
        }
        if delivery.outcome != "delivered":
            record["diagnostic"] = delivery.diagnostic
        records.append(("transport_responses", record))
    for incarnation, step in plan.schedule:
        record = {
            "incarnation": incarnation,
            "boundary": step.gate,
            "occurrence": step.occurrence,
            "stimulus": script,
            "fault": None if isinstance(step, Rendezvous) else step.fault,
        }
        if isinstance(step, FaultStep):
            record["site"] = step.site
            record["visit"] = step.visit
        records.append(("schedule", record))
    _check_call_correlation(script, wire, records)
    return records


def _check_call_correlation(script: str, wire: str, records: list[tuple[str, dict[str, Any]]]) -> None:
    """Every published offline handler output belongs to an actual model call."""
    published: set[tuple[int, str]] = set()
    for stream, record in records:
        if stream == "tool_responses":
            published.add((record["incarnation"], record["call_id"]))
    called: set[tuple[int, str]] = set()
    for stream, record in records:
        if stream != "provider_frames":
            continue
        payload = record["payload"]["value"]
        incarnation = record["incarnation"]
        if wire == "openai_completion":
            for choice in payload.get("choices", ()):
                for call in (choice.get("delta") or {}).get("tool_calls", ()):
                    if call.get("id"):
                        called.add((incarnation, call["id"]))
        else:
            if payload.get("type") == "content_block_start":
                block = payload.get("content_block") or {}
                if block.get("type") == "tool_use" and block.get("id"):
                    called.add((incarnation, block["id"]))
    unmatched = published - called
    if unmatched:
        raise AssertionError(f"{script}/{wire}: responses without a model call: {sorted(unmatched)!r}")


def encode_package(script: str, wire: str, records: list[tuple[str, dict[str, Any]]]) -> bytes:
    """Serialize one package: header line, then one tagged record per line."""
    header = {"format": corpus.FORMAT_VERSION, "script": script, "wire": wire, "streams": list(corpus.STREAM_NAMES)}
    lines = [corpus.MAGIC + "\t" + _json(header)]
    lines.extend(stream + "\t" + _json(record) for stream, record in records)
    return ("\n".join(lines) + "\n").encode("utf-8")


def _json(value: Any) -> str:
    return json.dumps(value, ensure_ascii=False, allow_nan=False, separators=(",", ":"), sort_keys=False)


def package_name(script: str, wire: str, sha256: str) -> str:
    return f"{script}.{wire}.{sha256}{PACKAGE_SUFFIX}"


def author_package(script: str, wire: str) -> tuple[str, bytes]:
    """Return the content-addressed file name and bytes of one selection."""
    data = encode_package(script, wire, build_records(script, wire))
    return package_name(script, wire, hashlib.sha256(data).hexdigest()), data


def author_all(out_dir: Path = DEFAULT_PACKAGES) -> list[Path]:
    """Write every authored package and verify it through the reader."""
    out_dir.mkdir(parents=True, exist_ok=True)
    written: list[Path] = []
    expected: set[str] = set()
    for script in corpus.REPLAY_NAMES:
        for wire in corpus.WIRE_NAMES:
            name, data = author_package(script, wire)
            path = out_dir / name
            path.write_bytes(data)
            expected.add(name)
            _verify_with_reader(path, script, wire)
            written.append(path)
    for stale in sorted(out_dir.glob("*" + PACKAGE_SUFFIX)):
        if stale.name not in expected:
            stale.unlink()
    return written


def _verify_with_reader(path: Path, script: str, wire: str) -> None:
    view = corpus.open_fixture(path, script, wire, path.name.split(".")[-2])
    try:
        for stream in corpus.STREAM_NAMES:
            for _ in view.records(stream):
                pass
    finally:
        view.close()


def check_packages(out_dir: Path = DEFAULT_PACKAGES) -> list[str]:
    """Report committed packages that differ from freshly authored bytes."""
    problems: list[str] = []
    present = {path.name for path in out_dir.glob("*" + PACKAGE_SUFFIX)}
    expected: set[str] = set()
    for script in corpus.REPLAY_NAMES:
        for wire in corpus.WIRE_NAMES:
            name, data = author_package(script, wire)
            expected.add(name)
            path = out_dir / name
            if not path.is_file():
                problems.append(f"missing package {name}")
            elif path.read_bytes() != data:
                problems.append(f"stale package bytes {name}")
            else:
                try:
                    _verify_with_reader(path, script, wire)
                except corpus.FixtureError as exc:
                    problems.append(f"unreadable package {name}: {exc}")
    problems.extend(f"unexpected package {name}" for name in sorted(present - expected))
    return problems


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=DEFAULT_PACKAGES)
    parser.add_argument("--check", action="store_true", help="verify committed packages instead of writing")
    options = parser.parse_args(argv)
    if options.check:
        problems = check_packages(options.out)
        for problem in problems:
            print(problem, file=sys.stderr)
        return 1 if problems else 0
    for path in author_all(options.out):
        print(path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
