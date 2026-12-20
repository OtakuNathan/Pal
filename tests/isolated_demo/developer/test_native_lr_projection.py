"""Frozen L projection over the real native model and libcurl upload path."""
from __future__ import annotations

from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import threading

import pytest

from pal.llm.ir import ImagePartIR, LLMMessageIR, MessageRole, PromptRegionIR, TextPartIR, ThinkingLevel, WireShape
from pal.llm.serde import message_to_payload, request_to_payload
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
from tests.isolated_demo.developer.test_native_tool_model_service import tool_request


def text(role, value, identity, *, region=PromptRegionIR.UNSPECIFIED):
    return LLMMessageIR(role, (TextPartIR(value),), message_id=identity, prompt_region=region)


def stamp(revision, generation=0, incarnation="resident", cut=None):
    return {"incarnation": incarnation, "cut": cut or f"cut-{generation}-{revision}",
            "revision": revision, "generation": generation}


def entry(action, request, *, segment=None, left_stamp=None, streaming=False, defer=False):
    result = {"action": action, "request": request_to_payload(request), "streaming": streaming, "defer": defer}
    if segment is not None:
        result["segment"] = [message_to_payload(m) for m in segment]
        result["stamp"] = left_stamp
    return result


def expected(shape, req, streaming=False):
    payload = codec_for_shape(shape).encode(req, ShapeContext(shape, "endpoint", "offline")).payload
    if streaming:
        payload["stream"] = True
        if shape == WireShape.OPENAI_COMPLETION:
            payload["stream_options"] = {"include_usage": True}
    return payload


def response(shape):
    if shape == WireShape.OPENAI_COMPLETION:
        return {"choices": [{"message": {"role": "assistant", "content": "ok"}, "finish_reason": "stop"}]}
    if shape == WireShape.ANTHROPIC_MESSAGES:
        return {"role": "assistant", "content": [{"type": "text", "text": "ok"}], "stop_reason": "end_turn"}
    if shape == WireShape.OPENAI_RESPONSE:
        return {"status": "completed", "output": [{"type": "message", "role": "assistant",
                "content": [{"type": "output_text", "text": "ok"}]}]}
    return {"status": "completed", "steps": [{"type": "model_output", "content": [{"type": "text", "text": "ok"}]}]}


@pytest.fixture
def build():
    if not (root := os.environ.get("PAL_NATIVE_MODEL_BUILD")):
        pytest.skip("native model module build not supplied")
    return Path(root).resolve()


def exchange(build, shape, steps, *, instructions=False, marker=False, fail_at=(), real_sse=False, heartbeat_response=False, reply=None, model_id=None):
    options = []
    if model_id is not None:
        assert model_id and not instructions and not marker
        options.append(f"model={model_id}")
    elif instructions:
        options.append("instructions")
    elif marker:
        options.append(marker if isinstance(marker, str) else "marker-explicit")
    seen = []
    lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def do_POST(self):
            raw = self.rfile.read(int(self.headers["Content-Length"]))
            assert self.headers["X-Arbitrary"] == "one"
            with lock:
                index = len(seen)
                seen.append(raw)
            failed = index in fail_at
            data = json.dumps({"type": "error", "error": {"type": "overloaded_error", "message": "fixture"}}
                              if failed else {"input_tokens": 41}
                              if self.path.endswith(("/input_tokens", "/count_tokens")) else reply if reply is not None else response(shape)).encode()
            if heartbeat_response and not failed and json.loads(raw).get("max_tokens") in (0, 1):
                data = json.dumps({"id": "heartbeat", "type": "message", "role": "assistant",
                    "content": [], "usage": {"input_tokens": 12, "output_tokens": 0,
                    "cache_read_input_tokens": 4000, "cache_creation_input_tokens": 0}}).encode()
            content_type = "application/json"
            if real_sse and not failed and json.loads(raw).get("stream"):
                from tests.isolated_demo.developer.test_native_model_service import stream_frames
                data = b"".join(stream_frames(shape == WireShape.ANTHROPIC_MESSAGES))
                content_type = "text/event-stream"
            self.send_response(503 if failed else 200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
    try:
        result = subprocess.run([str(build / "native_model_projection_driver"), str(build / f"pal_model_{shape.value}.so"),
                                 shape.value, f"http://127.0.0.1:{server.server_port}/v1", *options],
                                input=json.dumps(steps, ensure_ascii=False), text=True, capture_output=True, timeout=40)
        assert result.returncode == 0, (result.stdout, result.stderr)
        return json.loads(result.stdout), seen
    finally:
        server.shutdown(); server.server_close(); thread.join(2)


@pytest.mark.parametrize("shape", list(WireShape))
def test_frozen_left_warm_promotion_replacement_and_binding(build, shape):
    # Large stable bytes, small merge seam, and a fully closed tool round.
    left = (
        text(MessageRole.SYSTEM, 'system "quoted"\n继续\\' * 6000, "system", region=PromptRegionIR.STABLE_SYSTEM),
        text(MessageRole.DEVELOPER, "developer stable", "developer"),
        text(MessageRole.USER, "LARGE-LEFT-" * 90000, "large-user"),
        text(MessageRole.ASSISTANT, "accepted answer " * 30000, "large-assistant"),
        LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("old", "lookup", {"x": 4}),), message_id="old-call"),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR("old", "lookup", "old result"),), message_id="old-result"),
        text(MessageRole.USER, "left seam", "left-seam"),
    )
    right = (text(MessageRole.USER, "right one", "r1"), text(MessageRole.ASSISTANT, "right reply", "r2"))
    new_right = (text(MessageRole.USER, "right two", "r3"),)
    seed = (text(MessageRole.ASSISTANT, "COMPACTED", "seed"),)
    changed_seed = (text(MessageRole.ASSISTANT, "ALT SEED", "alt-seed"),)
    base = tool_request()
    req = lambda values: replace(base, messages=tuple(values))
    root = stamp(1)
    replacement = stamp(3, 1)
    bad = (LLMMessageIR(MessageRole.USER, (ImagePartIR("data:image/png;base64,Zml4dHVyZQ==", "image/png"),), message_id="bad"),)
    open_group = (LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("unclosed", "lookup", {}),), message_id="open"),)
    steps = [
        entry("full", req(left + right)),
        entry("seal", req(right), segment=left, left_stamp=root),
        entry("reuse", replace(req(new_right), policy=replace(base.policy, temperature=.7)), streaming=True),
        entry("extend", req(new_right), segment=right, left_stamp=stamp(2)),
        entry("reuse", req(())),
        entry("count_refused", req(new_right)),
        entry("bad_projection", req(new_right), segment=bad, left_stamp=stamp(99, 2)),
        entry("reuse", req(new_right)),
        entry("reload", req(new_right)),
        entry("seal", req(new_right), segment=seed, left_stamp=replacement),
        entry("seal", req(new_right), segment=changed_seed, left_stamp=replacement),
        entry("invalid_extend", req(new_right), segment=new_right, left_stamp=stamp(3, 1)),
        entry("invalid_seal", req(new_right), segment=open_group, left_stamp=stamp(4, 2)),
        entry("reuse", req(new_right)),
        entry("no_storage", req(new_right)),
    ]
    metrics, seen = exchange(build, shape, steps)
    assert len(metrics) == len(steps)
    expected_requests = [
        (req(left + right), False),
        (req(left + right), False),
        (replace(req(left + new_right), policy=replace(base.policy, temperature=.7)), True),
        (req(left + right + new_right), False),
        (req(left + right), False),
        (req(left + right + new_right), False),
        (req(left + right + new_right), False),
        (req(seed + new_right), False),
        (req(changed_seed + new_right), False),
        (req(changed_seed + new_right), False),
    ]
    assert [json.loads(raw) for raw in seen] == [expected(shape, req, stream) for req, stream in expected_requests]
    # Same native codec path and exactly same wire bytes: no round trip.
    assert seen[0] == seen[1]
    assert not metrics[0]["chunked"] and metrics[0]["sealed"] == 0
    assert metrics[1]["chunked"] and metrics[1]["reused"] == 0
    assert metrics[1]["submitted"] == len(seen[1])
    for i in (2, 3, 4, 7):
        row = metrics[i]
        assert row["chunked"] and row["reused"] > 1_000_000
        assert row["sealed"] < 10_000, row
    for i in (5, 6, 11, 12, 14):
        assert metrics[i]["admissions"] == 0
    # A new shape binding cannot borrow the earlier generation's encoder
    # state; same revision stamped onto different data also does not alias.
    assert metrics[8]["reused"] == 0 and metrics[8]["sealed"] > 1_000_000
    assert metrics[9]["reused"] == metrics[10]["reused"] == 0
    assert b"LARGE-LEFT" not in seen[-1]


@pytest.mark.parametrize("shape", list(WireShape))
def test_empty_root_preamble_and_role_seams(build, shape):
    base = tool_request()
    req = lambda values: replace(base, messages=tuple(values))
    cases = [
        ((), ()),
        ((text(MessageRole.SYSTEM, 'left "\\ 中文\n  ', "ls"),),
         (text(MessageRole.DEVELOPER, "  right system", "rs"), text(MessageRole.USER, "hello", "u"))),
        ((text(MessageRole.SYSTEM, "", "es"), text(MessageRole.DEVELOPER, "head", "d")), ()),
        ((text(MessageRole.SYSTEM, " \t\n ", "blank-left"),),
         (text(MessageRole.DEVELOPER, "not blank", "nonblank"),)),
        ((text(MessageRole.USER, "left user", "lu"),),
         (text(MessageRole.USER, "right user", "ru"),)),
        ((text(MessageRole.USER, "ask", "q"), text(MessageRole.ASSISTANT, "left answer", "la")),
         (text(MessageRole.ASSISTANT, "right answer", "ra"), text(MessageRole.DEVELOPER, "mid developer", "md"))),
    ]
    steps, want = [], []
    for i, (left, right) in enumerate(cases):
        steps.extend([entry("full", req(left + right)), entry("seal", req(right), segment=left, left_stamp=stamp(i+1)),
                      entry("reuse", req(right))])
        want.extend([expected(shape, req(left + right))] * 3)
    metrics, seen = exchange(build, shape, steps)
    assert [json.loads(raw) for raw in seen] == want
    for i in range(0, len(steps), 3):
        assert seen[i] == seen[i+1] == seen[i+2]
        assert not metrics[i]["chunked"]
        assert metrics[i+1]["chunked"] and metrics[i+2]["chunked"]


@pytest.mark.parametrize("shape", list(WireShape))
def test_replacement_does_not_change_inflight_upload(build, shape):
    base = tool_request()
    req = lambda values: replace(base, messages=tuple(values))
    old = (text(MessageRole.USER, "OLD-L-" * 100000, "old-user"),
           text(MessageRole.ASSISTANT, "old assistant", "old-assistant"))
    new = (text(MessageRole.ASSISTANT, "new seed", "new-seed"),)
    tail = (text(MessageRole.USER, "tail", "tail"),)
    steps = [entry("seal", req(tail), segment=old, left_stamp=stamp(1), defer=True),
             entry("seal", req(tail), segment=new, left_stamp=stamp(2, 1))]
    metrics, seen = exchange(build, shape, steps)
    assert len(seen) == 2
    assert sorted((json.loads(x) for x in seen), key=lambda x: len(json.dumps(x))) == [
        expected(shape, req(new + tail)), expected(shape, req(old + tail))]
    assert all(row["chunked"] for row in metrics)


@pytest.mark.parametrize("shape", list(WireShape))
@pytest.mark.parametrize("role", [MessageRole.USER, MessageRole.SYSTEM])
def test_large_open_seam_bytes_are_frozen_not_reencoded(build, shape, role):
    base = tool_request()
    req = lambda values: replace(base, messages=tuple(values))
    # A single L item is the entire seam. Its content must still be
    # resident-sealed, including the independently trim-able whitespace.
    value = 'L "quote" 中文\n' * 70000
    if role == MessageRole.SYSTEM:
        value += " " * 60000
    left = (text(role, value, "seam-left"),)
    next_role = MessageRole.DEVELOPER if role == MessageRole.SYSTEM else MessageRole.USER
    right = (text(next_role, "R addition ", "seam-right"),)
    next_right = (text(MessageRole.ASSISTANT, "close seam", "next"),)
    steps = [
        entry("full", req(left + right)),
        entry("seal", req(right), segment=left, left_stamp=stamp(1)),
        entry("reuse", req(right)),
        entry("reuse", req(next_right)),
        entry("extend", req(next_right), segment=right, left_stamp=stamp(2)),
    ]
    metrics, seen = exchange(build, shape, steps)
    assert seen[0] == seen[1] == seen[2]
    assert [json.loads(raw) for raw in seen] == [
        expected(shape, req(left + right)), expected(shape, req(left + right)),
        expected(shape, req(left + right)), expected(shape, req(left + next_right)),
        expected(shape, req(left + right + next_right)),
    ]
    for i in (2, 3, 4):
        assert metrics[i]["reused"] > 500_000
        assert metrics[i]["sealed"] < 10_000, metrics[i]


@pytest.mark.parametrize("shape", list(WireShape))
def test_storage_refusal_preserves_previous_projection(build, shape):
    base = tool_request()
    req = lambda values: replace(base, messages=tuple(values))
    left = (text(MessageRole.USER, "saved " * 100000, "old"),)
    tail = (text(MessageRole.USER, "tail", "tail"),)
    rejected = (text(MessageRole.SYSTEM, "new system", "new-system"),
                text(MessageRole.USER, "new user", "new-user"))
    steps = [entry("seal", req(tail), segment=left, left_stamp=stamp(1)),
             entry("storage_refused", req(tail), segment=rejected, left_stamp=stamp(2, 1)),
             entry("reuse", req(tail))]
    metrics, seen = exchange(build, shape, steps)
    assert len(seen) == 2 and seen[0] == seen[1]
    assert metrics[1]["sealed"] > 0 and metrics[1]["admissions"] == 0
    assert metrics[2]["reused"] > 500_000 and metrics[2]["sealed"] < 10_000


@pytest.mark.parametrize("shape", list(WireShape))
def test_detached_prefix_cache_matches_ordered_native_ranges(build, shape):
    original = tuple(text(MessageRole.USER, word * 100_000, str(i))
                     for i, word in enumerate(("A", "B", "C")))
    replacement = (replace(original[0], parts=(TextPartIR("D" * 100_000),)), *original[1:])
    right = (text(MessageRole.USER, "summarize", "instruction"),)
    request = replace(tool_request(), messages=right)
    cases = [
        (original, [(0, 1), (2, 1)]),
        (None, [(0, 1), (2, 1)]),
        (None, [(1, 1), (2, 1)]),
        (None, [(2, 1), (1, 1)]),
        (None, [(0, 1), (2, 1)]),
        (replacement, [(0, 1), (2, 1)]),
    ]
    steps = [dict(entry("detached", request, segment=segment), ranges=ranges)
             for segment, ranges in cases]
    metrics, bodies = exchange(build, shape, steps)
    backing = original
    for (segment, ranges), body in zip(cases, bodies, strict=True):
        if segment is not None:
            backing = segment
        selected = tuple(backing[first] for first, _ in ranges)
        assert json.loads(body) == expected(shape, replace(request, messages=selected + right))
    assert bodies[0] == bodies[1]
    assert metrics[1]["reused"] >= 200_000 and metrics[1]["sealed"] < 10_000
    assert all(metrics[i]["reused"] == 0 for i in (0, 2, 3, 4, 5))


@pytest.mark.parametrize("shape", list(WireShape))
def test_detached_wire_cache_respects_metadata_selection(build, shape):
    user = text(MessageRole.USER, "x" * 100_000, "same-id")
    tagged = replace(user, metadata={"result_snapshots": ["legacy local record"]})
    unknown = replace(tagged, metadata={**tagged.metadata, "future_policy": True})
    request = replace(tool_request(), messages=(text(MessageRole.USER, "next", "right"),))
    def step(segment=None, *, model=True, refused=False):
        return dict(entry("detached", request, segment=segment), ranges=[(0, 1)],
                    model_metadata=model, expect_unsupported=refused)
    rows, bodies = exchange(build, shape, [
        step((tagged,)), step(), step(model=False), step(model=False), step((unknown,)), step(model=False),
    ])
    assert [row["admissions"] for row in rows] == [1] * 6
    assert rows[1]["reused"] >= 100_000 and rows[1]["sealed"] < 10_000
    assert rows[3]["reused"] >= 100_000 and rows[3]["sealed"] < 10_000
    assert len(bodies) == 6 and all(body == bodies[0] for body in bodies)
    assert json.loads(bodies[0]) == expected(shape, replace(request, messages=(user, *request.messages)))

    # Historical context identity is owner-local for an ordinary message,
    # even when old records use noncanonical annotation spellings.
    context = replace(user, metadata={"pal_authored": "old", "scope_turn_id": "local",
                                     "context_key": ["old"], "history_fact": True,
                                     "source_tool_call_id": "old-call", "source_tool_name": "old-source"})
    rows, bodies = exchange(build, shape, [
        step((context,)), step(model=False), step(), step(),
        step((replace(context, metadata={"pal_authored": False, "scope_turn_id": ""}),)),
        step(model=False),
    ])
    assert [row["admissions"] for row in rows] == [1] * 6
    assert len(bodies) == 6 and all(body == bodies[0] for body in bodies)
    assert json.loads(bodies[0]) == expected(shape, replace(request, messages=(user, *request.messages)))
    assert rows[3]["reused"] >= 100_000 and rows[3]["sealed"] < 10_000

    # A real Prompt context carries its own historical revision and
    # Checklist facts. Neither the original nor a new annotation is wire.
    context = replace(user, semantic_kind="pal_prompt_context",
                      metadata={"pal_authored": True, "scope_turn_id": "turn",
                                "source_revision": 1, "checklist_active": True,
                                "remaining": ["one"], "remaining_count": 1})
    revised = replace(context, metadata={**context.metadata, "source_revision": 2,
                                        "remaining": ["one", "two"], "remaining_count": 2})
    rows, bodies = exchange(build, shape, [
        step((context,)), step(model=False), step(), step(), step((revised,)), step(model=False),
    ])
    assert [row["admissions"] for row in rows] == [1] * 6
    assert len(bodies) == 6 and all(body == bodies[0] for body in bodies)
    assert rows[3]["reused"] >= 100_000 and rows[3]["sealed"] < 10_000

    # Typed conversation owner data is excluded independently of the
    # legacy metadata selection. Generic model-view annotations are local.
    conversation = replace(user, metadata={"conversation_timestamp": "local only", "continuity_id": "seed",
                                           "from_user_id": 42, "source_metadata": {"origin": "fixture"},
                                           "control_payload": {"historical": True}})
    rows, bodies = exchange(build, shape, [
        step((conversation,)), step(model=False), step(),
        step((replace(conversation, metadata={**conversation.metadata, "future_policy": True}),)),
        step(model=False),
    ])
    assert [row["admissions"] for row in rows] == [1, 1, 1, 1, 1]
    assert len(bodies) == 5 and all(body == bodies[0] for body in bodies)

    skill = replace(user, semantic_kind="runtime_context_skill",
                    metadata={"skill_id": "first", "title": "Skill", "source_provider": "module",
                              "source_section": "context", "source_title": "first title"})
    renamed = replace(skill, metadata={**skill.metadata, "skill_id": "second", "source_title": "second title"})
    rows, bodies = exchange(build, shape, [
        step((skill,)), step(model=False), step(), step(), step((renamed,)), step(model=False),
    ])
    assert [row["admissions"] for row in rows] == [1, 1, 1, 1, 1, 1]
    assert len(bodies) == 6 and all(body == bodies[0] for body in bodies)
    assert rows[3]["reused"] >= 100_000 and rows[3]["sealed"] < 10_000

    summary = replace(text(MessageRole.ASSISTANT, "summary", "summary"),
                      semantic_kind="runtime_context_summary",
                      metadata={"schema": "pal.compaction.continuity.v1", "kind": "pal"})
    archive = replace(summary, metadata={**summary.metadata, "conversation_history": {"compact_op_id": "local", "extra": "opaque"}})
    unclassified = replace(summary, metadata={"conversation_history": {"compact_op_id": "not a classified summary"}})
    document = replace(summary, metadata={**summary.metadata, "summary": "different owner copy", "continuity": {"local": True},
                                          "memory_candidates": [{"title": "candidate"}], "compaction_diagnostics": ["old diagnostic"]})
    unknown = replace(document, metadata={**document.metadata, "future_policy": True})
    rows, bodies = exchange(build, shape, [step((summary,)), step((archive,)), step((document,)),
                                          step((unclassified,)), step((unknown,)), step(model=False)])
    assert [row["admissions"] for row in rows] == [1, 1, 1, 1, 1, 1]
    assert len(bodies) == 6 and all(body == bodies[0] for body in bodies)


def test_loaded_deepseek_image_publishes_typed_private_replay(build):
    shape = WireShape.ANTHROPIC_MESSAGES
    base = tool_request()
    request = replace(base, tools=(), messages=(text(MessageRole.USER, "question", "user"),),
                      policy=replace(base.policy, thinking_level=ThinkingLevel.OFF))
    # A truncated response fragment, not a requested or executable tool action.
    reply = {"id": "fixture-response", "role": "assistant", "model": "offline",
             "content": [{"type": "text", "text": "visible prefix\n<｜DSML｜tool_calls>"}],
             "stop_reason": "max_tokens", "usage": {"input_tokens": 7, "output_tokens": 12}}
    rows, bodies = exchange(build, shape, [entry("full", request)], marker="deepseek-replay", reply=reply)
    assert len(bodies) == 1 and rows[0]["admissions"] == 1
    assert "preserve_replay_for_output_recovery" not in bodies[0].decode()


@pytest.mark.parametrize("shape", list(WireShape))
def test_private_replay_control_refuses_unbound_user_message(build, shape):
    base = tool_request()
    user = text(MessageRole.USER, "normal input", "user")
    steps = []
    for raw in (True, False, "noncanonical"):
        marked = replace(user, metadata={"preserve_replay_for_output_recovery": raw})
        request = replace(base, tools=(), messages=(marked,))
        steps.append(dict(entry("full", request), expect_replay_refusal=True))
    rows, bodies = exchange(build, shape, steps)
    assert not bodies and all(row["admissions"] == 0 for row in rows)



@pytest.mark.parametrize("shape", list(WireShape))
def test_active_right_sealed_ranges_reuse_left_and_append_wire_chunks(build, shape):
    left = (
        text(MessageRole.SYSTEM, "frozen system " * 25_000, "system", region=PromptRegionIR.STABLE_SYSTEM),
        text(MessageRole.USER, "old request", "left-user"),
        text(MessageRole.ASSISTANT, "old response", "left-answer"),
    )
    first = (
        text(MessageRole.USER, "active body 😀 " * 18_000, "r1", region=PromptRegionIR.ACTIVE_INPUT),
        text(MessageRole.ASSISTANT, "previous answer", "r2", region=PromptRegionIR.ACTIVE_HISTORY),
    )
    ask = (text(MessageRole.USER, "followup", "r3", region=PromptRegionIR.ACTIVE_INPUT),)
    call = (LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("observed", "lookup", {"q": "value"}),), message_id="call"),)
    result = (LLMMessageIR(MessageRole.TOOL, (ToolResultIR("observed", "lookup", "result body"),), message_id="result"),)
    replacement = (replace(first[0], parts=(TextPartIR("changed " * 20_000),)), first[1])
    bad = (LLMMessageIR(MessageRole.USER, (ImagePartIR("data:image/png;base64,Zml4dHVyZQ==", "image/png"),), message_id="bad"),)
    tail = (text(MessageRole.USER, "new authored tail", "tail", region=PromptRegionIR.ACTIVE_DYNAMIC),)
    base = tool_request()

    def req(messages):
        return replace(base, messages=tuple(messages))

    def active(action, order, *, additions=(), segment=None, left_stamp=None, refused=False):
        step = entry(action, req(tail), segment=segment, left_stamp=left_stamp)
        step["active_order"] = order
        if additions:
            step["active_leaves"] = [[message_to_payload(m) for m in leaf] for leaf in additions]
        if refused:
            step["expect_unsupported"] = True
        return step

    steps = [
        entry("full", req(left + first + tail)),
        active("seal", [0], additions=(first,), segment=left, left_stamp=stamp(1)),
        active("reuse", [0]),
        active("reuse", [0, 1, 2, 3], additions=(ask, call, result)),
        active("reuse", [4, 1, 2, 3], additions=(replacement,)),
        active("reuse", [4, 1, 2, 3, 5], additions=(bad,), refused=True),
        active("reuse", [4, 1, 2, 3]),
        active("reuse", [0, 1, 2, 3]),
    ]
    metrics, seen = exchange(build, shape, steps)
    expected_requests = (
        left + first + tail,
        left + first + tail,
        left + first + tail,
        left + first + ask + call + result + tail,
        left + replacement + ask + call + result + tail,
        left + replacement + ask + call + result + tail,
        left + first + ask + call + result + tail,
    )
    assert [json.loads(value) for value in seen] == [expected(shape, req(value)) for value in expected_requests]
    assert seen[1] == seen[2] and seen[4] == seen[5] and seen[3] == seen[6]
    assert metrics[2]["reused"] > 450_000 and metrics[2]["sealed"] < 10_000
    assert metrics[3]["reused"] > 450_000 and metrics[3]["sealed"] < 10_000
    assert metrics[4]["reused"] > 300_000 and metrics[4]["sealed"] > 100_000
    assert metrics[5]["admissions"] == 0
    assert metrics[6]["reused"] > 400_000 and metrics[6]["sealed"] < 10_000


@pytest.mark.parametrize("shape", list(WireShape))
def test_request_root_instruction_is_ephemeral_and_reuses_frozen_wire(build, shape):
    base = tool_request()
    left = (
        text(MessageRole.SYSTEM, 'frozen "rules" 😀 ' * 20_000 + "  \n", "stable", region=PromptRegionIR.STABLE_SYSTEM),
        text(MessageRole.USER, "large chronological body " * 25_000, "old-user"),
        text(MessageRole.ASSISTANT, "last answer", "old-answer"),
    )
    active = (text(MessageRole.USER, "active history " * 30_000, "active", region=PromptRegionIR.ACTIVE_INPUT),)
    tail = (text(MessageRole.USER, "new question", "tail"),)
    one = 'finalization "one"\n继续\0'
    two = "replacement instruction"
    def req(messages, instruction=""):
        return replace(base, messages=tuple(messages), request_instructions=instruction)
    def projected(action, instruction, *, first=False):
        step = entry(action, req(tail, instruction), segment=left if first else None,
                     left_stamp=stamp(1) if first else None)
        step["active_order"] = [0]
        if first:
            step["active_leaves"] = [[message_to_payload(m) for m in active]]
        return step
    steps = [entry("full", req(left + active + tail, one)),
             projected("seal", one, first=True), projected("reuse", two),
             projected("reuse", ""), projected("reuse", one)]
    metrics, bodies = exchange(build, shape, steps, instructions=True)
    assert [json.loads(body) for body in bodies] == [
        expected(shape, req(left + active + tail, instruction)) for instruction in (one, one, two, "", one)]
    assert bodies[0] == bodies[1] == bodies[4]
    for row in metrics[2:]:
        assert row["reused"] > 1_000_000
        assert row["sealed"] < 10_000, row

    # Missing policy authority refuses before any external request, including
    # an offered frozen source; the next supported request still succeeds.
    rejected = projected("seal", one, first=True)
    rejected["expect_unsupported"] = True
    good = projected("reuse", "")
    rows, wire = exchange(build, shape, [rejected, good])
    assert [row["admissions"] for row in rows] == [0, 1]
    assert [json.loads(item) for item in wire] == [expected(shape, req(left + active + tail))]


@pytest.mark.parametrize("shape", list(WireShape))
def test_request_root_instruction_empty_and_split_head_seams(build, shape):
    base = tool_request()
    instruction = "  directive \n"
    multi_system = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("first"), TextPartIR("second")),
                                message_id="multi")
    cases = [
        ((), ()),
        ((text(MessageRole.SYSTEM, "   \n", "blank"),), ()),
        ((text(MessageRole.SYSTEM, "head  \n", "head"),), (text(MessageRole.USER, "user", "u"),)),
        ((text(MessageRole.SYSTEM, "head", "first"),),
         (text(MessageRole.DEVELOPER, "more head  ", "more"), text(MessageRole.USER, "user", "u"))),
        ((text(MessageRole.USER, "no root", "no-root"),), ()),
        ((multi_system,), (text(MessageRole.USER, "user", "u"),)),
    ]
    steps, want = [], []
    for i, (left, right) in enumerate(cases):
        complete = replace(base, messages=left + right, request_instructions=instruction)
        split = replace(complete, messages=right)
        steps += [entry("full", complete), entry("seal", split, segment=left, left_stamp=stamp(i + 1)),
                  entry("reuse", split)]
        want += [expected(shape, complete)] * 3
    _, bodies = exchange(build, shape, steps, instructions=True)
    assert [json.loads(body) for body in bodies] == want
    for i in range(0, len(bodies), 3):
        assert bodies[i] == bodies[i+1] == bodies[i+2]


def test_responses_empty_tool_output_keeps_previous_cache_boundary(build):
    active = PromptRegionIR.ACTIVE_HISTORY
    head = text(MessageRole.USER, "stable " * 1500, "u", region=PromptRegionIR.ACTIVE_INPUT)

    def round_trip(identity, content):
        return (
            LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR(identity, "lookup", {"x": 1}),),
                         message_id=identity + "-call", prompt_region=active),
            LLMMessageIR(MessageRole.TOOL, (ToolResultIR(identity, "lookup", content, ok=True),),
                         message_id=identity + "-result", prompt_region=active),
        )

    prefix = (head, *round_trip("previous", "ready"))
    empty = round_trip("empty", "")
    tail = round_trip("next", "done")
    req = replace(tool_request(), logical_scope_id="empty-output", messages=prefix + empty)
    extended = replace(req, messages=req.messages + tail)
    steps = [entry("full", req),
             entry("seal", replace(req, messages=empty), segment=prefix, left_stamp=stamp(1)),
             entry("reuse", replace(req, messages=empty + tail)),
             entry("seal", replace(req, messages=tail), segment=req.messages, left_stamp=stamp(2)),
             entry("full", extended)]
    _, seen = exchange(build, WireShape.OPENAI_RESPONSE, steps, marker=True)
    assert seen[0] == seen[1]
    assert seen[2] == seen[3] == seen[4]
    marker = {"mode": "explicit"}
    for i, raw in enumerate(seen):
        outputs = {x["call_id"]: x["output"] for x in json.loads(raw)["input"]
                   if x.get("type") == "function_call_output"}
        assert outputs["previous"][0]["prompt_cache_breakpoint"] == marker
        assert outputs["empty"] == [{"type": "input_text", "text": ""}]
        if i >= 2:
            assert outputs["next"][0]["prompt_cache_breakpoint"] == marker


def test_responses_marker_chase_reuses_unmarked_frozen_bytes(build):
    from pal.llm.prompt_cache import PromptCacheCoordinator
    from pal.shared.json_values import thaw_json

    shape = WireShape.OPENAI_RESPONSE
    base = tool_request()
    ctx = ShapeContext(shape, "endpoint", "offline", capabilities={"prompt_cache": {
        "protocol": "openai_responses_explicit", "mode": "explicit"}}, base_url="http://127.0.0.1:1/v1")
    left = (text(MessageRole.SYSTEM, 'root } \" 中文 ' * 12000, "s", region=PromptRegionIR.STABLE_SYSTEM),
            *(text(MessageRole.USER, f"retained {i} " * 16000, f"u{i}", region=PromptRegionIR.SETTLED_HISTORY) for i in range(8)))
    r1 = (text(MessageRole.USER, "tail one", "r1", region=PromptRegionIR.ACTIVE_INPUT),)
    r2 = (*r1, text(MessageRole.USER, "tail two", "r2", region=PromptRegionIR.ACTIVE_HISTORY))
    r3 = (*r2, text(MessageRole.USER, "tail three", "r3", region=PromptRegionIR.ACTIVE_HISTORY))
    req = lambda values: replace(base, messages=tuple(values), logical_scope_id="marker-reuse")
    steps = [entry("full", req(left + r1)), entry("seal", req(r1), segment=left, left_stamp=stamp(1)),
             entry("reuse", req(r2)), entry("storage_refused", req(r2), segment=left, left_stamp=stamp(2, 1)),
             entry("reuse", req(r3))]
    metrics, seen = exchange(build, shape, steps, marker=True)
    print("marker projection metrics:", json.dumps(metrics, separators=(",", ":")))
    coordinator = PromptCacheCoordinator()
    expected_payloads = []
    for current in (r1, r1, r2, r3):
        complete = req(left + current)
        raw = codec_for_shape(shape).encode(complete, ctx)
        plan = coordinator.plan(complete, ctx, raw)
        encoded = coordinator.inject(raw, plan)
        expected_payloads.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
    assert [json.loads(raw) for raw in seen] == expected_payloads
    assert seen[0] == seen[1]
    assert metrics[1]["chunked"] and metrics[1]["reused"] == 0
    assert metrics[3]["admissions"] == 0
    for metric_index, wire_index in ((2, 2), (4, 3)):
        assert metrics[metric_index]["reused"] > 1_000_000
        assert metrics[metric_index]["sealed"] < 4096
        assert metrics[metric_index]["submitted"] == len(seen[wire_index])


@pytest.mark.parametrize("replay_location", ["none", "left", "active"])
def test_marker_generation_count_share_binding_and_reuse_exact_wire(build, replay_location):
    from pal.llm.compaction import token_count_payload
    from pal.llm.ir import ReplayEnvelope
    from pal.llm.prompt_cache import PromptCacheCoordinator
    from pal.shared.json_values import thaw_json

    shape = WireShape.OPENAI_RESPONSE
    ctx = ShapeContext(shape, "endpoint", "offline",
        capabilities={"prompt_cache": {"protocol": "openai_responses_explicit", "mode": "explicit"}},
        base_url="http://127.0.0.1:1/v1")
    base = tool_request()
    left = (text(MessageRole.SYSTEM, "root " * 12000, "s", region=PromptRegionIR.STABLE_SYSTEM),
            *(text(MessageRole.USER, f"retained {i} " * 16000, f"u{i}", region=PromptRegionIR.SETTLED_HISTORY) for i in range(8)))
    replay = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),), message_id="replay",
        prompt_region=PromptRegionIR.SETTLED_HISTORY if replay_location == "left" else PromptRegionIR.ACTIVE_HISTORY,
        replay=ReplayEnvelope(shape, "endpoint", "offline",
            {"output": [{"type": "message", "role": "assistant", "id": "done", "status": "completed",
                "content": [{"type": "output_text", "text": "done", "prompt_cache_breakpoint": {"mode": "explicit"}}]}]}))
    if replay_location == "left":
        left = (*left, replay)
    active = (replay,) if replay_location == "active" else ()
    r1 = (text(MessageRole.USER, "tail one", "r1", region=PromptRegionIR.ACTIVE_INPUT),)
    r2 = (*r1, text(MessageRole.USER, "tail two", "r2", region=PromptRegionIR.ACTIVE_HISTORY))
    r3 = (*r2, text(MessageRole.USER, "tail three", "r3", region=PromptRegionIR.ACTIVE_HISTORY))
    req = lambda values: replace(base, messages=tuple(values), logical_scope_id="marker-count-reuse")
    steps = [entry("seal", req(r1), segment=left, left_stamp=stamp(1)),
             entry("count", req(r1)), entry("reuse", req(r2)), entry("count", req(r2)),
             entry("reuse", req(r3))]
    if active:
        steps[0]["active_leaves"] = [[message_to_payload(m) for m in active]]
        for step in steps:
            step["active_order"] = [0]
    metrics, seen = exchange(build, shape, steps, marker=True)
    print("marker count inspection metrics:", json.dumps(metrics, separators=(",", ":")))
    oracle = PromptCacheCoordinator()
    want = []
    for index, current in enumerate((r1, r1, r2, r2, r3)):
        complete = req(left + active + current)
        raw = codec_for_shape(shape).encode(complete, ctx)
        if index in (1, 3):
            want.append(token_count_payload(thaw_json(raw.payload)))
        else:
            plan = oracle.plan(complete, ctx, raw)
            encoded = oracle.inject(raw, plan)
            want.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
    assert [json.loads(value) for value in seen] == want
    for index in (2, 3, 4):
        assert metrics[index]["reused"] > 1_000_000
        assert metrics[index]["sealed"] < 4096
    if replay_location == "left":
        assert metrics[1]["reused"] == 0 and metrics[1]["sealed"] > 1_000_000
    else:
        assert metrics[1]["reused"] > 1_000_000 and metrics[1]["sealed"] < 4096


def chat_marker_context(mode, gateway):
    return ShapeContext(WireShape.OPENAI_COMPLETION, "endpoint", "offline",
        capabilities={"prompt_cache": {"protocol": "openrouter_openai_explicit" if gateway else "openai_chat_explicit", "mode": mode}},
        base_url="http://127.0.0.1:1/v1")


def chat_marker_oracle(request, context):
    from pal.llm.prompt_cache import PromptCacheCoordinator
    from pal.shared.json_values import thaw_json
    codec = codec_for_shape(WireShape.OPENAI_COMPLETION)
    raw = codec.encode(request, context)
    coordinator = PromptCacheCoordinator()
    plan = coordinator.plan(request, context, raw)
    encoded = coordinator.inject(raw, plan)
    return {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}, plan


def chat_marker_wire(request, context):
    return chat_marker_oracle(request, context)[0]


def assert_chat_marker_evidence(row, plan, request, context):
    from pal.llm.cache_wire import boundary_at
    from pal.llm.native_model_service import MarkerLabel
    evidence = row["markers"]
    assert evidence["key"] == plan.cache_key
    assert evidence["prefix"] == plan.estimated_prefix_tokens
    assert evidence["context"] == max((span.estimated_cache_prefix_tokens for span in plan.prepared_encoded.message_spans), default=0)
    assert len(evidence["points"]) == len(plan.breakpoints)
    for actual, expected in zip(evidence["points"], plan.breakpoints):
        assert actual["root"] == 1
        assert ("messages", actual["item"], "content", actual["block"]) == expected.path
        assert actual["lane"] == 0
        assert actual["id"] == expected.message_id
        assert actual["position"] == next(i for i, m in enumerate(request.messages) if m.message_id == expected.message_id)
        assert MarkerLabel(actual["label"]).name.lower() == expected.label
        boundary = boundary_at(plan.prepared_encoded, expected.message_id, expected.path)
        assert boundary is not None
        assert actual["fingerprint"] == boundary.fingerprint
        assert actual["tokens"] == boundary.coordinate == expected.prefix_tokens
    from pal.llm.cache_diagnostics import describe_request
    from pal.llm.prompt_cache import PromptCacheCoordinator
    raw = codec_for_shape(WireShape.OPENAI_COMPLETION).encode(request, context)
    encoded = PromptCacheCoordinator().inject(raw, plan)
    portable = describe_request(request, raw, encoded)
    actual = row["description"]
    assert actual["_items"] == [list(item) for item in portable["_items"]]
    assert actual["components"] == portable["components"]
    assert actual["parameters_hash"] == portable["parameters_hash"]


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
@pytest.mark.parametrize("gateway", [False, True])
@pytest.mark.parametrize("head_kind", ["merged", "array", "empty", "unicode", "mixed", "none"])
def test_completion_marker_wire_parity_at_every_merge_cut(build, mode, gateway, head_kind):
    from pal.llm.ir import ReplayEnvelope
    shape = WireShape.OPENAI_COMPLETION
    stable = PromptRegionIR.STABLE_SYSTEM
    settled = PromptRegionIR.SETTLED_HISTORY
    active = PromptRegionIR.ACTIVE_INPUT
    history = PromptRegionIR.ACTIVE_HISTORY
    dynamic = PromptRegionIR.ACTIVE_DYNAMIC
    if head_kind == "merged":
        head = (text(MessageRole.SYSTEM, 'system } \" 中文 \t  ', "s0", region=stable),
                text(MessageRole.DEVELOPER, "  developer \n", "s1", region=stable))
    elif head_kind == "array":
        head = (LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("block0"), TextPartIR("block1")), message_id="s0", prompt_region=stable),
                text(MessageRole.DEVELOPER, "developer", "s1", region=stable))
    elif head_kind == "mixed":
        head = (text(MessageRole.SYSTEM, "stable \u3000", "s0", region=stable),
                text(MessageRole.DEVELOPER, "  retained", "s1", region=settled),
                text(MessageRole.SYSTEM, " \u2007", "s2", region=dynamic))
    elif head_kind == "empty":
        head = (text(MessageRole.SYSTEM, "", "s0", region=stable), text(MessageRole.DEVELOPER, "", "s1", region=stable))
    elif head_kind == "unicode":
        head = (text(MessageRole.SYSTEM, "\u3000first\u00a0", "s0", region=stable),
                text(MessageRole.DEVELOPER, "\u2007second\u202f", "s1", region=stable),
                text(MessageRole.SYSTEM, "\u2003", "s2", region=stable))
    else:
        head = ()
    replay_content = ([{"type": "text", "text": "old answer", "cache_control": {"type": "ephemeral"}}]
                      if head_kind == "array" else "old answer")
    replay = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("old answer"),), message_id="old-answer",
        prompt_region=settled, replay=ReplayEnvelope(shape, "endpoint", "offline",
            {"message": {"role": "assistant", "content": replay_content, "prompt_cache_breakpoint": {"mode": "explicit"}}}))
    multi = LLMMessageIR(MessageRole.USER, (TextPartIR("active one"), TextPartIR("active two")), message_id="active",
                         prompt_region=active, metadata={"continuity_part_index": 0})
    calls = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("call"), ToolCallIR("a", "tool", {}), ToolCallIR("b", "tool", {})),
                         message_id="calls", prompt_region=history)
    results = (LLMMessageIR(MessageRole.TOOL, (ToolResultIR("a", "tool", "first"),), message_id="result-a", prompt_region=history),
               LLMMessageIR(MessageRole.TOOL, (ToolResultIR("b", "tool", "second"),), message_id="result-b", prompt_region=history))
    messages = (*head, text(MessageRole.USER, "early", "u0", region=settled),
                text(MessageRole.USER, "merged early", "u1", region=settled), replay, multi,
                text(MessageRole.USER, "active merged", "active-merged", region=active), calls, *results,
                text(MessageRole.USER, "followup", "followup", region=history),
                text(MessageRole.DEVELOPER, "dynamic context", "dynamic", region=dynamic),
                text(MessageRole.USER, "after cutoff", "after", region=history))
    complete = replace(tool_request(), messages=messages, logical_scope_id="chat-marker",
                       request_instructions="root suffix } \" 中文")
    context = chat_marker_context(mode, gateway)
    expected, plan = chat_marker_oracle(complete, context)
    steps = [entry("full", complete)]
    calls_at = messages.index(calls)
    leaf = 0
    for cut in range(len(messages) + 1):
        right = replace(complete, messages=messages[cut:])
        # L owns only closed tool groups. Active pins may end within a group.
        inside_group = calls_at < cut < calls_at + 3
        first = entry("seal", right, segment=messages[:calls_at if inside_group else cut], left_stamp=stamp(cut + 1))
        repeat = entry("reuse", right)
        if inside_group:
            first["active_leaves"] = [[message_to_payload(m) for m in messages[calls_at:cut]]]
            first["active_order"] = repeat["active_order"] = [leaf]
            leaf += 1
        steps.extend((first, repeat))
    marker = "marker-" + ("gateway-" if gateway else "") + mode
    metrics, seen = exchange(build, shape, steps, marker=marker)
    assert len(seen) == len(steps)
    for index, raw in enumerate(seen):
        assert json.loads(raw) == expected, index
        assert raw == seen[0], index
        assert_chat_marker_evidence(metrics[index], plan, complete, context)
    assert all(row["admissions"] == 1 for row in metrics)


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
def test_completion_marker_reuses_frozen_string_and_array_seams(build, mode):
    shape = WireShape.OPENAI_COMPLETION
    base = tool_request()
    left = (text(MessageRole.SYSTEM, 'root } \" 中文 ' * 30000 + "  \t", "s", region=PromptRegionIR.STABLE_SYSTEM),
            text(MessageRole.USER, "retained a " * 60000, "u1", region=PromptRegionIR.SETTLED_HISTORY),
            text(MessageRole.USER, "retained b " * 60000, "u2", region=PromptRegionIR.SETTLED_HISTORY))
    r1 = (text(MessageRole.USER, "tail one", "r1", region=PromptRegionIR.ACTIVE_INPUT),)
    r2 = (*r1, text(MessageRole.USER, "tail two", "r2", region=PromptRegionIR.ACTIVE_HISTORY))
    r3 = (*r2, text(MessageRole.ASSISTANT, "closed", "r3", region=PromptRegionIR.ACTIVE_HISTORY))
    req = lambda values: replace(base, messages=tuple(values), logical_scope_id="chat-marker-reuse", request_instructions="root tail")
    changed = lambda values: replace(req(values), request_instructions="changed root guidance")
    steps = [entry("full", req(left + r1)), entry("seal", req(r1), segment=left, left_stamp=stamp(1)),
             entry("reuse", req(r2)), entry("storage_refused", req(r2), segment=left, left_stamp=stamp(2, 1)),
             entry("reuse", req(r3)), entry("reuse", changed(r3)), entry("reuse", changed(r3))]
    metrics, seen = exchange(build, shape, steps, marker="marker-" + mode)
    requests = [req(left + right) for right in (r1, r1, r2, r3)] + [changed(left + r3)] * 2
    oracles = [chat_marker_oracle(value, chat_marker_context(mode, False)) for value in requests]
    assert [json.loads(raw) for raw in seen] == [payload for payload, _ in oracles]
    for index, complete, (_, plan) in zip((0, 1, 2, 4, 5, 6), requests, oracles):
        assert_chat_marker_evidence(metrics[index], plan, complete, chat_marker_context(mode, False))
    assert seen[0] == seen[1]
    assert metrics[3]["admissions"] == 0
    for index in (2, 4, 5, 6):
        assert metrics[index]["reused"] > 1_000_000
        assert metrics[index]["sealed"] < 4096
    assert metrics[5]["markers"] == metrics[6]["markers"] != metrics[4]["markers"]
    assert metrics[2]["description"]["shared"] >= 4
    assert metrics[6]["description"]["shared"] >= 4
    print("chat marker seam metrics:", json.dumps(metrics, separators=(",", ":")))


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
def test_completion_marker_empty_and_dynamic_only_wire(build, mode):
    shape = WireShape.OPENAI_COMPLETION
    cases = [((), ""), ((), "prepend guidance"),
             ((text(MessageRole.USER, "", "empty", region=PromptRegionIR.ACTIVE_INPUT),), ""),
             ((LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("one"), TextPartIR("two")), message_id="head-array", prompt_region=PromptRegionIR.STABLE_SYSTEM),), "long unclaimed guidance" * 30),
             ((text(MessageRole.DEVELOPER, "context only", "dynamic", region=PromptRegionIR.ACTIVE_DYNAMIC),), ""),
             ((text(MessageRole.SYSTEM, "", "blank system", region=PromptRegionIR.STABLE_SYSTEM),
               text(MessageRole.DEVELOPER, "", "blank merged", region=PromptRegionIR.STABLE_SYSTEM)), "")]
    steps, expected, plans = [], [], []
    ctx = chat_marker_context(mode, False)
    for i, (messages, instructions) in enumerate(cases):
        complete = replace(tool_request(), messages=messages, logical_scope_id="chat-empty", request_instructions=instructions)
        steps += [entry("full", complete),
                  entry("seal", replace(complete, messages=()), segment=messages, left_stamp=stamp(i + 1)),
                  entry("reuse", replace(complete, messages=()))]
        payload, plan = chat_marker_oracle(complete, ctx)
        expected.extend([payload] * 3)
        plans.extend([(complete, plan)] * 3)
    metrics, seen = exchange(build, shape, steps, marker="marker-" + mode)
    assert [json.loads(raw) for raw in seen] == expected
    for row, (complete, plan) in zip(metrics, plans):
        assert_chat_marker_evidence(row, plan, complete, ctx)


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
def test_completion_marker_reuses_active_array_seam_extension(build, mode):
    shape = WireShape.OPENAI_COMPLETION
    stable = text(MessageRole.SYSTEM, "head", "s", region=PromptRegionIR.STABLE_SYSTEM)
    first = text(MessageRole.USER, "a " * 400_000, "active-a", region=PromptRegionIR.ACTIVE_INPUT)
    second = text(MessageRole.USER, "b " * 400_000, "active-b", region=PromptRegionIR.ACTIVE_HISTORY)
    tail = text(MessageRole.USER, "small R", "r", region=PromptRegionIR.ACTIVE_HISTORY)
    req = lambda values: replace(tool_request(), messages=tuple(values), logical_scope_id="chat-active")
    a = entry("seal", req(()), segment=(stable,), left_stamp=stamp(1))
    a["active_leaves"], a["active_order"] = [[message_to_payload(first)]], [0]
    b = entry("reuse", req(()))
    b["active_leaves"], b["active_order"] = [[message_to_payload(second)]], [0, 1]
    c = entry("reuse", req((tail,)))
    c["active_order"] = [0, 1]
    d = entry("reuse", req((tail,)))
    d["active_order"] = [0]
    metrics, seen = exchange(build, shape, [a,b,c,d], marker="marker-" + mode)
    ctx = chat_marker_context(mode, False)
    requests = [req(values) for values in ((stable, first), (stable, first, second),
                                          (stable, first, second, tail), (stable, first, tail))]
    oracles = [chat_marker_oracle(value, ctx) for value in requests]
    assert [json.loads(raw) for raw in seen] == [payload for payload, _ in oracles]
    for row, complete, (_, plan) in zip(metrics, requests, oracles):
        assert_chat_marker_evidence(row, plan, complete, ctx)
    assert metrics[1]["reused"] > 700_000
    assert metrics[2]["reused"] > 1_500_000 and metrics[2]["sealed"] < 4096


def test_completion_marker_late_system_seam_and_root_guidance(build):
    shape = WireShape.OPENAI_COMPLETION
    stable = PromptRegionIR.STABLE_SYSTEM
    messages = (text(MessageRole.SYSTEM, "leading", "head", region=stable),
                text(MessageRole.USER, "history", "u", region=PromptRegionIR.SETTLED_HISTORY),
                text(MessageRole.SYSTEM, "late system\u3000", "late", region=stable),
                text(MessageRole.DEVELOPER, "\u2003late developer", "late-merged", region=stable),
                text(MessageRole.USER, "current", "active", region=PromptRegionIR.ACTIVE_INPUT))
    complete = replace(tool_request(), messages=messages, request_instructions="append only to leading head", logical_scope_id="late-system")
    steps = [entry("full", complete)]
    for cut in range(len(messages) + 1):
        right = replace(complete, messages=messages[cut:])
        steps.append(entry("seal", right, segment=messages[:cut], left_stamp=stamp(cut + 1)))
    _, seen = exchange(build, shape, steps, marker="marker-explicit")
    want = chat_marker_wire(complete, chat_marker_context("explicit", False))
    assert [json.loads(raw) for raw in seen] == [want] * len(steps)
    assert all(raw == seen[0] for raw in seen)


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
def test_completion_raw_diagnostics_reuse_retained_unit_pins(build, mode):
    shape = WireShape.OPENAI_COMPLETION
    ctx = chat_marker_context(mode, False)
    left = (text(MessageRole.SYSTEM, "head", "stable", region=PromptRegionIR.STABLE_SYSTEM),
            *(text(MessageRole.USER if i % 2 == 0 else MessageRole.ASSISTANT,
                   f"retained row {i}", f"settled-{i}", region=PromptRegionIR.SETTLED_HISTORY) for i in range(512)))
    first = (text(MessageRole.USER, "active", "active", region=PromptRegionIR.ACTIVE_INPUT),)
    second = (*first, text(MessageRole.DEVELOPER, "dynamic suffix", "dynamic", region=PromptRegionIR.ACTIVE_DYNAMIC))
    req = lambda values: replace(tool_request(), messages=tuple(values), logical_scope_id="chat-unit-pins")
    metrics, seen = exchange(build, shape, [entry("seal", req(first), segment=left, left_stamp=stamp(1)),
        entry("reuse", req(second)), entry("reuse", req(first))], marker="marker-" + mode)
    assert len(seen) == 3
    for row, raw, right in zip(metrics, seen, (first, second, first)):
        complete = req(left + right)
        expected, plan = chat_marker_oracle(complete, ctx)
        assert json.loads(raw) == expected
        assert_chat_marker_evidence(row, plan, complete, ctx)
    for row in metrics[1:]:
        assert row["description"]["shared"] >= 1024
        assert row["description"]["compared"] < 16


def test_completion_dual_marker_same_message_orders_interior_before_last(build):
    from pal.llm.cache_diagnostics import describe_request
    from pal.llm.prompt_cache import PromptCacheCoordinator
    shape = WireShape.OPENAI_COMPLETION
    ctx = chat_marker_context("explicit", False)
    stable = text(MessageRole.SYSTEM, "root", "stable", region=PromptRegionIR.STABLE_SYSTEM)
    multi = LLMMessageIR(MessageRole.USER, (TextPartIR("first"), TextPartIR("last")), message_id="multi",
        prompt_region=PromptRegionIR.ACTIVE_INPUT, metadata={"continuity_part_index": 0})
    complete = replace(tool_request(), messages=(stable, multi), logical_scope_id="chat-dual-marker")
    expected, plan = chat_marker_oracle(complete, ctx)
    metrics, seen = exchange(build, shape, [entry("full", complete),
        entry("seal", replace(complete, messages=(multi,)), segment=(stable,), left_stamp=stamp(1))], marker="marker-explicit")
    assert [json.loads(raw) for raw in seen] == [expected, expected]
    for row in metrics:
        assert_chat_marker_evidence(row, plan, complete, ctx)
    raw = codec_for_shape(shape).encode(complete, ctx)
    portable = describe_request(complete, raw, PromptCacheCoordinator().inject(raw, plan))
    points = sorted(metrics[0]["markers"]["points"], key=lambda p: (p["position"], p["item"], p["block"]))
    applied = [{"path": ["messages", p["item"], "content", p["block"], "prompt_cache_breakpoint"],
                "message_id": p["id"], "parent_item_type": p["parent"]} for p in points]
    assert [p["id"] for p in points] == ["stable", "multi", "multi"]
    assert applied == portable["applied_marker_paths"]


def test_closed_responses_checkpoint_restarts_without_left_ir(build, tmp_path):
    """Use the installed shape's actual reused chunks, never a re-encoded L."""
    if not (build / "native_closed_wire_checkpoint_driver").exists():
        pytest.skip("requires resident journal and closed wire checkpoint driver")
    shape = WireShape.OPENAI_RESPONSE
    base = tool_request()
    large = "private-checkpoint-marker-😀" + '甲\n"\\' * 25000
    left = (text(MessageRole.USER, large, "u1"), text(MessageRole.ASSISTANT, "accepted", "a1"))
    addition = (text(MessageRole.USER, "lookup", "u2"),
                LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("old", "lookup", {"x": 4}),), message_id="call"),
                LLMMessageIR(MessageRole.TOOL, (ToolResultIR("old", "lookup", "ok"),), message_id="result"),
                text(MessageRole.ASSISTANT, "finished", "a2"))
    right = replace(base, messages=(text(MessageRole.USER, "fresh R", "tail"),))
    next_right = replace(base, messages=(text(MessageRole.USER, "changed R 👋", "next"),))
    metrics, seen = exchange(build, shape, [
        entry("seal", right, segment=left, left_stamp=stamp(1)),
        dict(entry("reuse", right), capture_prefix=True),
        entry("extend", right, segment=addition, left_stamp=stamp(2)),
        dict(entry("reuse", right), capture_prefix=True),
        entry("reuse", next_right),
        entry("full", right),
        entry("full", next_right),
    ])
    chunks = metrics[3]["prefix_chunks"]
    assert len(chunks) == 2 and chunks[:1] == metrics[1]["prefix_chunks"]
    assert seen[2] == seen[3] and "".join(c["wire"] for c in chunks).encode() in seen[3]

    # This independent oracle indexes actual emitted object boundaries. The
    # cold reader receives neither IR nor the previous request envelope.
    blocks = []
    for ordinal, (receipt, messages) in enumerate(zip(chunks, (left, addition), strict=True)):
        chunk = receipt["wire"]
        ends = []
        pos = 0
        for message in messages:
            if ordinal or pos:
                assert chunk[pos] == ","
                pos += 1
            _, pos = json.JSONDecoder().raw_decode(chunk, pos)
            ends.append(len(chunk[:pos].encode()))
        assert pos == len(chunk)
        assert ends == receipt["ends"]
        blocks.append({**receipt, "satellite": {
            "message_ids": [m.message_id for m in messages], "private": "never-emit",
        }})

    def invoke(action, payload):
        result = subprocess.run([build / "native_closed_wire_checkpoint_driver", action, tmp_path],
                                input=json.dumps(payload, ensure_ascii=False), capture_output=True, text=True, timeout=20)
        assert result.returncode == 0, result.stderr
        return json.loads(result.stdout)

    sizes = invoke("write", {"blocks": blocks})
    assert len(sizes) == 2 and 0 < sizes[1] < sizes[0] // 10
    for path in tmp_path.rglob("*"):
        if path.is_file():
            assert b"private-checkpoint-marker" not in path.read_bytes()
    recovered = invoke("read", json.loads(seen[5]))
    changed = invoke("read", json.loads(seen[6]))
    assert changed["request"].encode() == seen[4] != seen[3]
    assert changed["index"] == recovered["index"]
    assert recovered["request"].encode() == seen[3]
    assert "never-emit" not in recovered["request"]
    for restored, block in zip(recovered["index"], blocks, strict=True):
        assert restored["satellite"] == block["satellite"] and restored["ends"] == block["ends"]
        assert "wire" not in restored
    # Distinct binding, fresh request root, identical closed-input contract.
    # Build the independent full-IR oracle through a new shape instance.
    target = "offline-compatible"
    full = replace(next_right, messages=left + addition + next_right.messages)
    _, target_wire = exchange(build, shape, [entry("full", next_right), entry("full", full)], model_id=target)
    assert json.loads(target_wire[1])["model"] == target != json.loads(seen[4])["model"]
    switch = {"shape": shape.value, "generation": "closed-input-v1",
              "policy": "ordinary/no-markers/medium", "request": json.loads(target_wire[0])}
    switched = invoke("switch", switch)
    assert switched["request"].encode() == target_wire[1]
    assert switched["index"] == recovered["index"]
    for mismatch in ({"shape": WireShape.ANTHROPIC_MESSAGES.value},
                     {"generation": "closed-input-v2"}, {"policy": "ordinary/no-markers/high"}):
        assert invoke("switch", switch | mismatch) == {"refusal": "incompatible"}
    # Failed checks and a compatible read must leave the original usable.
    assert invoke("read", json.loads(seen[5])) == recovered

    log, = (tmp_path / "data/core").glob("resident_state.v2.*.log")
    # Each write receipt includes replacement of the fixed-size authenticated head.
    head_size = (log.parent / "resident_state.v2.head").stat().st_size
    assert log.stat().st_size + len(sizes) * head_size == sum(sizes)
    with log.open("r+b") as disk:
        disk.seek(-1, os.SEEK_END)
        last = disk.read(1)
        disk.seek(-1, os.SEEK_END)
        disk.write(bytes([last[0] ^ 1]))
    assert invoke("reject", {}) == {"rejected": True}
    print("wire bytes", [len(chunk["wire"].encode()) for chunk in chunks], "journal write bytes including head", sizes)


@pytest.mark.parametrize("destination", ["compatible", "changed", "unbound", "reordered", "replacement"])
def test_responses_switch_reuses_only_admitted_closed_ranges(build, destination):
    left = (text(MessageRole.USER, "大" * 40000, "a"), text(MessageRole.USER, "b", "b"))
    request = replace(tool_request(), messages=(text(MessageRole.USER, "new R", "right"),))
    ranges = [(0, 1), (1, 1)]
    target = list(reversed(ranges)) if destination == "reordered" else ranges
    replacement = left if destination == "replacement" else None
    rows, bodies = exchange(build, WireShape.OPENAI_RESPONSE, [
        dict(entry("detached", request, segment=left), ranges=ranges, exchange_probe=True),
        dict(entry("detached", request, segment=replacement), ranges=target, destination=destination),
    ])
    source, result = map(json.loads, bodies)
    assert source["model"] == "offline" and result["model"] == "other"
    items = source["input"]
    if destination == "reordered":
        items[0], items[1] = items[1], items[0]
    assert result["input"] == items
    if destination == "compatible":
        assert rows[1]["reused"] >= 120000 and rows[1]["sealed"] < 10000
    else:
        assert rows[1]["reused"] == 0 and rows[1]["sealed"] >= 120000
