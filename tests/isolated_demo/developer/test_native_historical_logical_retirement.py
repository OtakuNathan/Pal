"""Historical inline results retire through the actual passive logical owner.

All tool calls/results are synthetic historical data. No tool is registered,
called, or granted file access. The independent legacy process supplies the
canonical records, wire representation, and expected logical retirement.
"""
from __future__ import annotations

import asyncio
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import hashlib
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import threading

import pytest

from pal.memory.persistence.journal import open_resident_journal
from tests.isolated_demo.developer.test_native_bundle_deployment import (
    _build, _command, _environment, _run, _seed,
)  # noqa: F401
from tests.isolated_demo.developer.test_native_historical_artifact_projection import _resident


def _legacy_fixture(tmp_path, logical, shape, snapshot=False, *, opaque=False):
    root = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not root:
        pytest.skip("pinned independent legacy source required")
    legacy = Path(root).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    home = tmp_path / "oracle-home"
    home.mkdir()
    script = """
import copy, json, sys
from pal.execution.session_state import FileSnapshot, FileResultLease, InMemoryLogicalExecutionState
from pal.llm.ir import LLMMessageIR, MessageRole, LLMRequestIR, GenerationPolicyIR, WireShape
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
from pal.llm.serde import message_to_payload
from pal.llm.shapes.openai_completion import OpenAICompletionCodec
from pal.llm.shapes.openai_response import OpenAIResponseCodec
from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
from pal.llm.shapes.gemini import GeminiInteractionsCodec
from pal.llm.shapes.base import ShapeContext
from pal.shared.result_snapshot import ResultSnapshotRef
fixture = json.load(sys.stdin)
state = fixture["logical"]
session = state["sessions"]["pal:resident"]
session["snapshots"]["fixture:logical-only"] = FileSnapshot("fixture:logical-only", "fixture-digest", 8, False, 1, 6).to_dict()
for identity in ("closed-result", "older-retained-result", "unrelated-result"):
    session["file_results"][identity] = FileResultLease(identity, "fixture:logical-only", "fixture-digest", 8,
                                                       ((1, 3),), created_user_turn=1).to_dict()
state["sessions"]["other:fixture"] = copy.deepcopy(session)
owner = InMemoryLogicalExecutionState()
owner.install_prepared_state(owner.prepare_restore_state(state))
before = owner.snapshot_state()
removed = owner.retire_results(execution_lifetime_id="pal:resident", result_ids=("closed-result", "older-retained-result"))
assert removed == ("closed-result", "older-retained-result")
after = owner.snapshot_state()
snapshot = fixture["snapshot"]
if isinstance(snapshot, dict):
    refs = (ResultSnapshotRef.from_dict(snapshot),)
else:
    refs = (ResultSnapshotRef("a"*32, "/private-fixture-never-opened", "b"*64, 42, "closed-result"),) if snapshot else ()
call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("closed-result", "read_checklist", {}),), message_id="historical-tool-call")
result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("closed-result", "read_checklist", "synthetic closed result", snapshot_refs=refs),),
                     message_id="historical-tool-result")
request = LLMRequestIR((call, result), (), GenerationPolicyIR(64, tool_choice="none"))
shape = WireShape(fixture["shape"])
context = ShapeContext(shape, "fixture-" + fixture["model"], fixture["model"], capabilities={"continuation_mode": "full"})
codec = {WireShape.OPENAI_COMPLETION: OpenAICompletionCodec, WireShape.OPENAI_RESPONSE: OpenAIResponseCodec,
         WireShape.ANTHROPIC_MESSAGES: AnthropicMessagesCodec, WireShape.GEMINI_INTERACTIONS: GeminiInteractionsCodec}[shape]()
field = "messages" if shape in (WireShape.OPENAI_COMPLETION, WireShape.ANTHROPIC_MESSAGES) else "input"
wire = codec.encode(request, context).payload[field]
print(json.dumps({"before": before, "after": after, "raw": [message_to_payload(call), message_to_payload(result)], "wire": wire}))
"""
    result = subprocess.run(
        [sys.executable, "-c", script], cwd=legacy,
        env={"PATH": os.environ["PATH"], "HOME": str(home), "PYTHONPATH": str(legacy / "src"),
             "PYTHONNOUSERSITE": "1", "LANG": "C.UTF-8"},
        input=json.dumps({"logical": logical, "snapshot": snapshot, "shape": shape, "model": "gpt-6.2-sol" if opaque else "offline"}), capture_output=True, text=True, timeout=20,
    )
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


ROUTES = {
    "openai_completion": "/chat/completions",
    "openai_response": "/responses",
    "anthropic_messages": "/messages",
    "gemini_interactions": "/interactions",
}


@pytest.fixture
def historical_provider(shape, operation):
    seen = []

    signed = {"type": "compaction", "content": "private compacted left", "signature": "synthetic-signature"}

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if self.path.endswith(("/input_tokens", "/count_tokens", ":countTokens")):
                response = {"input_tokens": 35, "total_tokens": 35, "totalTokens": 35}
            elif "compaction" in body:
                assert shape == "anthropic_messages" and self.path == "/v1/messages"
                assert "compact-2026-09-04" in self.headers.get("anthropic-beta", "")
                assert body["compaction"] == {"type": "summarize"} and not body.get("stream")
                seen.append(body)
                response = {"id": "msg_compact", "type": "message", "model": body["model"], "role": "assistant",
                            "content": [dict(signed)], "stop_reason": "compaction",
                            "usage": {"input_tokens": 0, "output_tokens": 0, "iterations": [
                                {"type": "compaction", "input_tokens": 1800, "output_tokens": 80}]}}
                if operation == "opaque_failed":
                    response["content"][0].pop("signature")
            elif self.path.endswith("/responses/compact"):
                assert (operation.startswith("opaque_") or operation.startswith("custody-opaque-compact")) and not body.get("tools")
                seen.append(body)
                response = {"output": [{"type": "message", "role": "user",
                                        "content": [{"type": "input_text", "text": "private compacted left"}]},
                                       {"type": "compaction", "id": "cmp_fixture",
                                        "encrypted_content": "SYNTHETIC_WINDOW_" * 10}],
                            "usage": {"input_tokens": 1800, "output_tokens": 80}}
                if operation == "custody-opaque-compact-keep":
                    response["output"][0]["content"][0]["text"] = '[spilled snapshot_id="' + "a" * 32 + '" total_bytes=44]'
                if operation == "opaque_jpeg":
                    response["output"][0]["content"].append({
                        "type": "input_image", "detail": "auto",
                        "image_url": "data:image/jpeg;base64,/9j/2Q==",
                    })
                if operation == "opaque_failed":
                    response["output"][1].pop("encrypted_content")
                if operation == "opaque_retains_inline":
                    # A synthetically returned historical call cannot be
                    # promoted into the ordinary opaque successor.
                    response["output"].append({"type": "function_call", "call_id": "inert",
                                               "name": "read_checklist", "arguments": "{}"})
            else:
                if shape == "anthropic_messages" and operation == "opaque_compact" and len(seen) == 3:
                    assert "compact-2026-09-04" in self.headers.get("anthropic-beta", "")
                    assert body["messages"][0] == {"role": "assistant", "content": [signed]}
                assert self.path == "/v1" + ROUTES[shape], self.path
                assert not body.get("tools"), body
                seen.append(body)
                n = len(seen)
                compact = "Produce a bounded continuity checkpoint" in json.dumps(body)
                text = f"answer {n}"
                if compact:
                    text = json.dumps({"schema": "pal.compaction.continuity.v1", "kind": "pal",
                                       "summary": {"summary": "Private left summary."},
                                       "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
                                       "retained_result_refs": []})
                    if operation in {"custody-compact-keep", "custody-compact-unknown"}:
                        assert "a" * 32 in json.dumps(body)
                        selection = ("a" if operation == "custody-compact-keep" else "b") * 32
                        text = json.dumps({**json.loads(text), "retained_result_refs": [selection, selection]})
                    if operation in {"failed", "custody-compact-failed"}:
                        text = "invalid checkpoint fixture"
                if shape == "openai_completion":
                    response = {"id": f"fixture-{n}", "model": body["model"],
                                "choices": [{"index": 0, "message": {"role": "assistant", "content": text},
                                             "finish_reason": "stop"}],
                                "usage": {"prompt_tokens": 20, "completion_tokens": 4, "total_tokens": 24}}
                elif shape == "openai_response":
                    response = {"id": f"resp_{n}", "object": "response", "model": body["model"],
                                "status": "completed", "output": [{"type": "message", "id": f"msg_{n}",
                                "role": "assistant", "status": "completed",
                                "content": [{"type": "output_text", "text": text, "annotations": []}]}],
                                "usage": {"input_tokens": 20, "output_tokens": 4, "total_tokens": 24}}
                elif shape == "anthropic_messages":
                    response = {"id": f"msg_{n}", "type": "message", "model": body["model"], "role": "assistant",
                                "content": [{"type": "text", "text": text}], "stop_reason": "end_turn",
                                "usage": {"input_tokens": 20, "output_tokens": 4}}
                else:
                    response = {"id": f"interaction_{n}", "model": body["model"], "status": "completed",
                                "steps": [{"type": "model_output", "content": [{"type": "text", "text": text}]}],
                                "usage": {"total_input_tokens": 20, "total_output_tokens": 4, "total_tokens": 24}}
            data = json.dumps(response).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        yield f"http://127.0.0.1:{server.server_port}/v1", seen
    finally:
        server.shutdown()
        server.server_close()
        worker.join(3)


@pytest.mark.parametrize("shape,operation",
    [(shape, operation) for shape in ROUTES for operation in ("compact", "jpeg", "reset", "failed", "snapshot")] +
    [("openai_response", "opaque_jpeg"), ("openai_response", "opaque_compact"), ("openai_response", "opaque_failed"),
     ("openai_response", "opaque_retains_inline"), ("anthropic_messages", "opaque_compact"), ("anthropic_messages", "opaque_failed")])
def test_historical_inline_result_retirement_on_actual_resident(tmp_path, historical_provider, shape, operation):
    root = tmp_path / "r"
    url, seen = historical_provider
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        capabilities = json.loads(connection.execute("SELECT capabilities_blob FROM llm_endpoints").fetchone()[0])
        capabilities["prompt_cache"] = {"enabled": False}
        if shape == "gemini_interactions":
            capabilities["continuation_mode"] = "full"
        connection.execute("UPDATE llm_endpoints SET supports_tools=1,wire_shape=?,capabilities_blob=?",
                           (shape, json.dumps(capabilities)))
        if operation in ("jpeg", "opaque_jpeg"):
            connection.execute("UPDATE llm_endpoints SET supports_vision=1,input_modalities_blob=?,context_window=65536",
                               (json.dumps(["text", "image"]),))
    build = _build()
    executable = build / "pal-native"
    opaque = operation.startswith("opaque_")
    extra = ()
    if opaque:
        def artifact(identity):
            image = next(build.glob(f"pal_model_{identity}.*"))
            return {"identity": identity, "path": str(image), "revision": "opaque-historical-fixture"}
        manifest = root / "opaque.json"
        manifest.write_text(json.dumps({"schema": "pal.native.dialogue.v4", "modules": ["memory", "checklist", "execution"],
            "shapes": [artifact(shape)], "assemblies": [artifact("fixture_opaque_assembly")],
            "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True}}))
        capabilities["native_model"]["assembly"] = "fixture_opaque_assembly"
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET endpoint_id='fixture-gpt-6.2-sol',model_id='gpt-6.2-sol',default_thinking_level='low',thinking_levels_blob=?,capabilities_blob=?",
                               (json.dumps(["low", "high"]), json.dumps(capabilities)))
            connection.execute("UPDATE pal_runtime_settings SET setting_value='fixture-gpt-6.2-sol' WHERE setting_key='active_llm_endpoint_id'")
        extra = ("--deployment", str(manifest))
    started = _run(executable, root, "private initial history\n/quit\n", extra=extra)
    assert started[1]["event"] == "reply"
    journal = open_resident_journal(root)
    checkpoint = journal.read()
    assert checkpoint["sequence"] == 1
    execution = checkpoint["modules"]["execution"]["payload"]
    oracle = _legacy_fixture(tmp_path, execution["logical_execution"], shape, snapshot=operation == "snapshot", opaque=opaque)
    execution["logical_execution"] = oracle["before"]
    turn = checkpoint["modules"]["memory"]["payload"]["l1_turns"][0]
    original = turn["messages"]
    if operation in ("jpeg", "opaque_jpeg"):
        user = next(message for message in original if message["role"] == "user")
        user["parts"].append({"kind": "image", "source": "data:image/jpeg;base64,/9j/2Q==", "media_type": "image/jpeg"})
    turn["messages"] = [*original[:-1], *oracle["raw"], original[-1]]
    turn["metadata"]["compact_retained_result_refs"] = ["older-retained-result"]
    assert journal.save(checkpoint) and journal.sequence == 2
    journal.close()
    if operation == "snapshot":
        result = subprocess.run(_command(executable, root), env=_environment(), input="", capture_output=True, text=True, timeout=30)
        assert result.returncode != 0
        assert "reference_owner" in result.stdout + result.stderr or "restore" in result.stdout + result.stderr
        assert len(seen) == 1
        assert open_resident_journal(root, read_only=True).read()["sequence"] == 2
        return

    # Confirm actual ordinary history wire first. This is historical replay,
    # not a tool invocation; the provider never emits tool calls.
    ready, replies = asyncio.run(_resident(root, executable, ["private after historical result"], extra=extra))
    assert ready["checkpoint"] == 2
    assert replies[0][-1]["type"] == "llm_done", replies
    field = "messages" if shape in ("openai_completion", "anthropic_messages") else "input"

    def assert_historical_wire(body):
        if operation in ("jpeg", "opaque_jpeg"):
            assert "/9j/2Q==" in json.dumps(body[field])
        rows, expected = body[field], oracle["wire"]
        assert expected and sum(rows[i:i + len(expected)] == expected for i in range(len(rows))) == 1, (expected, rows)

    assert len(seen) == 2
    assert_historical_wire(seen[-1])
    assert not seen[-1].get("tools")
    before = open_resident_journal(root, read_only=True).read()
    old_execution = before["modules"]["execution"]["payload"]
    # Independently authored legacy expectation plus the already committed
    # ordinary user turn. The lease retirement must not change the clock.
    expected_after = old_execution["logical_execution"].copy()
    expected_after = json.loads(json.dumps(expected_after))
    expected_after["sessions"]["pal:resident"]["file_results"] = oracle["after"]["sessions"]["pal:resident"]["file_results"]

    command = "/reset-confirmed" if operation == "reset" else "/compact"
    ready, replies = asyncio.run(_resident(root, executable, [command], extra=extra))
    assert ready["checkpoint"] == before["sequence"]
    after = open_resident_journal(root, read_only=True).read()
    actual = after["modules"]["execution"]["payload"]
    if operation in ("failed", "opaque_failed", "opaque_retains_inline"):
        assert replies[0][-1]["type"] == "error", replies
        assert actual == old_execution
        assert after["modules"]["memory"]["payload"]["l1_turns"] == before["modules"]["memory"]["payload"]["l1_turns"]
        assert len(seen) == 3 and not list((root / "data/conversation-history").glob("*.jsonl"))
        return
    assert replies[0][-1]["type"] == "done", replies
    if operation in ("compact", "jpeg", "opaque_compact", "opaque_jpeg"):
        assert len(seen) == 3
        assert_historical_wire(seen[-1])
        assert actual["logical_execution"] == expected_after
        assert actual["turn_contexts"] == old_execution["turn_contexts"]
    else:
        assert len(seen) == 2 and actual["logical_execution"] == {"sessions": {}}
        assert actual["turn_contexts"] == {}
    assert actual["result_snapshots"] == {"refs": []}
    ready, replies = asyncio.run(_resident(root, executable, ["private after logical retirement"], extra=extra))
    assert replies[0][-1]["type"] == "llm_done", replies
    assert "closed-result" not in json.dumps(seen[-1])
    if shape=="openai_response" and operation in ("opaque_compact", "opaque_jpeg"):
        assert any(row.get("type") == "compaction" and row.get("id") == "cmp_fixture" for row in seen[-1][field])
    if operation == "opaque_jpeg":
        assert json.dumps(seen[-1][field]).count("/9j/2Q==") == 1
    assert "private after logical retirement" in json.dumps(seen[-1])
    assert not seen[-1].get("tools")
    if operation == "opaque_jpeg":
        # The next compact consumes a prior opaque window, not a fresh
        # top-level image. Its opaque bytes must survive both restarts.
        count = len(seen)
        _, replies = asyncio.run(_resident(root, executable, ["/compact"], extra=extra))
        assert replies[0][-1]["type"] == "done", replies
        assert len(seen) == count + 1
        source = seen[-1][field]
        assert json.dumps(source).count("/9j/2Q==") == 1
        assert [item.get("encrypted_content") for item in source if item.get("type") == "compaction"] == [
            "SYNTHETIC_WINDOW_" * 10
        ]


@pytest.mark.parametrize("shape,operation",
    [(shape, op) for shape in ROUTES for op in ("custody-existing", "custody-compact")] +
    [("openai_response", "custody-missing"), ("openai_completion", "custody-module-only"),
     ("openai_completion", "custody-history-only"), ("openai_completion", "custody-conflict"),
     ("openai_completion", "custody-history-conflict"), ("openai_completion", "custody-shared"),
     ("openai_completion", "custody-symlink"), ("openai_completion", "custody-debt-conflict"),
     ("openai_completion", "custody-unknown-debt"), ("openai_completion", "custody-reset-failed"),
     ("openai_completion", "custody-reset-published-failed"),
     ("openai_completion", "custody-cleanup-failed"), ("openai_completion", "custody-mixed"),
     ("openai_completion", "custody-compact-keep"), ("openai_completion", "custody-compact-unknown"),
     ("openai_response", "custody-opaque-compact-keep"),
     ("openai_completion", "custody-compact-mixed"), ("openai_completion", "custody-compact-failed"),
     ("openai_completion", "custody-compact-cleanup-failed"), ("openai_response", "custody-opaque-compact"),
     ("openai_completion", "custody-compact-shared-right"), ("openai_completion", "custody-compact-unbound")])
def test_historical_snapshot_custody_on_actual_resident(tmp_path, historical_provider, shape, operation):
    """Keep historical custody and join only the exact durable reset retirement."""
    root = tmp_path / "r"
    url, seen = historical_provider
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        capabilities = json.loads(connection.execute("SELECT capabilities_blob FROM llm_endpoints").fetchone()[0])
        capabilities["prompt_cache"] = {"enabled": False}
        if shape == "gemini_interactions":
            capabilities["continuation_mode"] = "full"
        connection.execute("UPDATE llm_endpoints SET supports_tools=1,wire_shape=?,capabilities_blob=?",
                           (shape, json.dumps(capabilities)))
    build = _build()
    executable = build / "pal-native"
    opaque = operation.startswith("custody-opaque-compact")
    extra = ()
    if opaque:
        def artifact(identity):
            return {"identity": identity, "path": str(next(build.glob(f"pal_model_{identity}.*"))),
                    "revision": "opaque-historical-snapshot-fixture"}
        manifest = root / "opaque.json"
        manifest.write_text(json.dumps({"schema": "pal.native.dialogue.v4", "modules": ["memory", "checklist", "execution"],
            "shapes": [artifact(shape)], "assemblies": [artifact("fixture_opaque_assembly")],
            "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True}}))
        capabilities["native_model"]["assembly"] = "fixture_opaque_assembly"
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET endpoint_id='fixture-gpt-6.2-sol',model_id='gpt-6.2-sol',default_thinking_level='low',thinking_levels_blob=?,capabilities_blob=?",
                               (json.dumps(["low", "high"]), json.dumps(capabilities)))
            connection.execute("UPDATE pal_runtime_settings SET setting_value='fixture-gpt-6.2-sol' WHERE setting_key='active_llm_endpoint_id'")
        extra = ("--deployment", str(manifest))
    partial = operation == "custody-compact-shared-right"
    shared = operation == "custody-shared" or partial
    postcommit_failure = operation == "custody-reset-published-failed"
    started = _run(executable, root, "private initial history\n" + ("private second history\n" if shared else "") + "/quit\n", extra=extra)
    assert started[1]["event"] == "reply"
    if postcommit_failure:
        # Establish the real current calendar layout before the fault.
        _, warm = asyncio.run(_resident(root, executable, ["/compact", "private after initial archive"]))
        assert [frames[-1]["type"] for frames in warm] == ["done", "llm_done"], warm
    initial_requests = len(seen)
    directory = root / "data/result-snapshots"
    directory.mkdir(parents=True, exist_ok=True)
    content = b"private snapshot body must never be read into wire"
    identity = "a" * 32
    path = directory / (identity + ".txt")
    outside = tmp_path / "unrelated-private-file"
    if operation == "custody-symlink":
        outside.write_bytes(content)
        path.symlink_to(outside)
    elif operation != "custody-missing":
        path.write_bytes(content)
    reference = {"snapshot_id": identity, "path": str(path), "digest": hashlib.sha256(content).hexdigest(),
                 "size_bytes": len(content), "origin_call_id": "closed-result", "coverage": "unknown"}
    retained_ref = None
    retained_path = directory / ("b" * 32 + ".txt")
    if partial:
        retained_path.write_bytes(b"private shared right snapshot")
        retained_ref = dict(reference, snapshot_id="b" * 32, path=str(retained_path),
                            size_bytes=len(b"private shared right snapshot"), digest=hashlib.sha256(b"private shared right snapshot").hexdigest())
    unbound = None
    unbound_path = directory / ("c" * 32 + ".txt")
    if operation in {"custody-mixed", "custody-compact-mixed"}:
        unbound_path.write_bytes(b"unbound managed record")
        unbound = dict(reference, snapshot_id="c" * 32, path=str(unbound_path),
                       size_bytes=len(b"unbound managed record"), digest=hashlib.sha256(b"unbound managed record").hexdigest())
    journal = open_resident_journal(root)
    checkpoint = journal.read()
    initial_sequence = checkpoint["sequence"]
    initial_turns = len(checkpoint["modules"]["memory"]["payload"]["l1_turns"])
    execution = checkpoint["modules"]["execution"]["payload"]
    oracle = _legacy_fixture(tmp_path, execution["logical_execution"], shape,
                             snapshot=False if operation in {"custody-module-only", "custody-compact-unbound"} else reference, opaque=opaque)
    execution["logical_execution"] = oracle["before"]
    if operation != "custody-history-only":
        module_ref = dict(reference)
        if operation == "custody-conflict":
            module_ref["digest"] = "b" * 64
        execution["result_snapshots"]["refs"] = [module_ref] + ([unbound] if unbound else []) + ([retained_ref] if retained_ref else [])
        if operation == "custody-debt-conflict":
            execution["result_snapshots"]["pending_retirements"] = [identity]
        if operation == "custody-unknown-debt":
            execution["result_snapshots"]["pending_retirements"] = ["c" * 32]
    turn = checkpoint["modules"]["memory"]["payload"]["l1_turns"][-1 if postcommit_failure else 0]
    original = turn["messages"]
    turn["messages"] = [*original[:-1], *oracle["raw"], original[-1]]
    if operation == "custody-history-conflict":
        result = turn["messages"][-2]["parts"][0]
        conflicting = dict(reference, digest="b" * 64)
        result["snapshot_refs"].append(conflicting)
    if shared:
        other = checkpoint["modules"]["memory"]["payload"]["l1_turns"][1]
        duplicate = json.loads(json.dumps(oracle["raw"]))
        for message in duplicate:
            message["message_id"] += "-second"
            message["parts"][0]["call_id"] = "second-closed-result"
        if partial:
            # L owns one unique snapshot and shares the other with closed
            # R. Keep R's immutable record and exact reference on Compact.
            turn["messages"][-2]["parts"][0]["snapshot_refs"].append(retained_ref)
            duplicate[-1]["parts"][0]["snapshot_refs"] = [retained_ref]
            checkpoint["modules"]["memory"]["payload"]["history_root"]["cut"]["turn_count"] = 1
        other["messages"] = [*other["messages"][:-1], *duplicate, other["messages"][-1]]
    original_rows = [json.loads(json.dumps(row["messages"])) for row in checkpoint["modules"]["memory"]["payload"]["l1_turns"]]
    assert journal.save(checkpoint) and journal.sequence == initial_sequence + 1
    journal.close()
    if operation in {"custody-conflict", "custody-history-conflict", "custody-symlink", "custody-debt-conflict", "custody-unknown-debt"}:
        result = subprocess.run(_command(executable, root), env=_environment(), input="", capture_output=True,
                                text=True, timeout=30)
        assert result.returncode != 0 and "restore" in result.stdout + result.stderr, result.stdout
        assert len(seen) == initial_requests and open_resident_journal(root, read_only=True).read()["sequence"] == initial_sequence + 1
        assert (outside if operation == "custody-symlink" else path).read_bytes() == content
        return

    if partial:
        before = open_resident_journal(root, read_only=True).read()
        joined = {}
        def observe(line):
            if line == "private same resident after partial compact":
                joined["checkpoint"] = open_resident_journal(root, read_only=True).read()
        ready, replies = asyncio.run(_resident(root, executable, ["/compact", "private same resident after partial compact"], before_command=observe))
        assert ready["checkpoint"] == before["sequence"] and [frames[-1]["type"] for frames in replies] == ["done", "llm_done"], replies
        assert len(seen) == initial_requests + 2 and "second-closed-result" not in json.dumps(seen[-2])
        assert "second-closed-result" in json.dumps(seen[-1])
        after = joined["checkpoint"]
        assert after["sequence"] == before["sequence"] + 2
        assert after["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": [retained_ref]}
        turns = after["modules"]["memory"]["payload"]["l1_turns"]
        assert len(turns) == 2 and turns[0]["turn_id"] == "compact-summary"
        assert turns[1] == before["modules"]["memory"]["payload"]["l1_turns"][1]
        assert not path.exists() and retained_path.read_bytes() == b"private shared right snapshot"
        continued = open_resident_journal(root, read_only=True).read()
        assert continued["sequence"] == after["sequence"] + 3
        assert continued["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": [retained_ref]}
        ready, replies = asyncio.run(_resident(root, executable, ["private after partial compact"]))
        assert ready["checkpoint"] == continued["sequence"] and replies[0][-1]["type"] == "llm_done"
        assert "second-closed-result" in json.dumps(seen[-1]) and str(retained_path) not in json.dumps(seen)
        final = open_resident_journal(root, read_only=True).read()
        assert final["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": [retained_ref]}
        assert retained_path.read_bytes() == b"private shared right snapshot"
        return

    ready, replies = asyncio.run(_resident(root, executable, ["private after snapshot restore"], extra=extra))
    assert ready["checkpoint"] == initial_sequence + 1 and replies[0][-1]["type"] == "llm_done", replies
    field = "messages" if shape in ("openai_completion", "anthropic_messages") else "input"
    assert any(seen[-1][field][i:i + len(oracle["wire"])] == oracle["wire"] for i in range(len(seen[-1][field])))
    before = open_resident_journal(root, read_only=True).read()
    assert before["sequence"] == initial_sequence + 4
    assert before["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": [reference] + ([unbound] if unbound else [])}
    assert [row["messages"] for row in before["modules"]["memory"]["payload"]["l1_turns"][:initial_turns]] == original_rows

    if operation.startswith("custody-compact") or opaque:
        fail_cleanup = operation == "custody-compact-cleanup-failed"
        fail_candidate = operation in {"custody-compact-failed", "custody-compact-unknown"}
        retired = operation != "custody-compact-unbound" and not operation.endswith("-keep")
        retained = ([reference] if not retired else []) + ([unbound] if unbound else [])
        wrong = b"x" * len(content)
        def corrupt(line):
            if fail_cleanup and line == "/compact":
                path.write_bytes(wrong)
        commands = ["/compact", "private refused after cleanup failure"] if fail_cleanup else ["/compact"]
        ready, replies = asyncio.run(_resident(root, executable, commands, extra=extra, before_command=corrupt))
        assert ready["checkpoint"] == before["sequence"]
        assert len(seen) == initial_requests + 2
        assert any(seen[-1][field][i:i + len(oracle["wire"])] == oracle["wire"] for i in range(len(seen[-1][field])))
        assert str(path) not in json.dumps(seen) and content.decode() not in json.dumps(seen)
        compacted = open_resident_journal(root, read_only=True).read()
        if fail_candidate:
            assert replies[0][-1]["type"] == "error", replies
            assert compacted == before and path.read_bytes() == content
            return
        if fail_cleanup:
            assert replies[0][-1]["type"] == replies[1][-1]["type"] == "error", replies
            failure = json.loads(replies[0][-1]["error_text"])[-1]
            assert failure["event"] == "compact_failed" and failure["installed"] and not failure["ready"]
            assert failure["snapshot_cleanup"]["requested"] == 1 and failure["snapshot_cleanup"]["confirmed"] == 0
            assert compacted["sequence"] == before["sequence"] + 1
            assert compacted["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": [reference], "pending_retirements": [identity]}
            assert path.read_bytes() == wrong
            path.write_bytes(content)
        else:
            assert replies[0][-1]["type"] == "done", replies
            event = next(json.loads(frame["text"].splitlines()[0]) for frame in replies[0]
                         if frame.get("text", "").startswith("{") and json.loads(frame["text"].splitlines()[0])["event"] == "compacted")
            assert event["checkpoint"] == before["sequence"] + 1 + int(retired)
            if retired:
                assert event["snapshot_cleanup"]["requested"] == event["snapshot_cleanup"]["confirmed"] == 1
            else:
                assert "snapshot_cleanup" not in event
            assert compacted["sequence"] == before["sequence"] + 1 + int(retired)
            assert compacted["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": retained}
            assert path.exists() is not retired
        assert len(compacted["modules"]["memory"]["payload"]["l1_turns"]) == 1
        assert compacted["modules"]["memory"]["payload"]["l1_turns"][0]["turn_id"] == "compact-summary"
        previous = before["modules"]["execution"]["payload"]
        actual = compacted["modules"]["execution"]["payload"]
        logical = json.loads(json.dumps(previous["logical_execution"]))
        # The separate logical oracle fixture includes an older summary
        # reference which this physical fixture never placed in History.
        # Keep that unbound logical lease while retiring the actual call.
        logical["sessions"]["pal:resident"]["file_results"].pop("closed-result")
        assert actual["logical_execution"] == logical and actual["turn_contexts"] == previous["turn_contexts"]
        archive = list((root / "data/conversation-history").glob("*.jsonl"))
        assert archive and "private initial history" in "".join(file.read_text() for file in archive)
        ready, replies = asyncio.run(_resident(root, executable, ["private after snapshot compact"], extra=extra))
        assert ready["checkpoint"] == compacted["sequence"] + int(fail_cleanup) and replies[-1][-1]["type"] == "llm_done"
        if retired:
            assert not path.exists()
        else:
            assert path.read_bytes() == content
        if unbound:
            assert unbound_path.read_bytes() == b"unbound managed record"
        assert "closed-result" not in json.dumps(seen[-1]) and str(path) not in json.dumps(seen)
        after = open_resident_journal(root, read_only=True).read()
        assert after["sequence"] == ready["checkpoint"] + 3
        assert after["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": retained}
        if operation.endswith("-keep"):
            assert identity in json.dumps(seen[-1])
            assert content.decode() not in json.dumps(seen[-1])
            assert path.read_bytes() == content
            ready, replies = asyncio.run(_resident(root, executable, ["/compact"], extra=extra))
            assert replies[0][-1]["type"] == "done", replies
            assert path.read_bytes() == content
            assert str(path) not in json.dumps(seen)
            assert open_resident_journal(root, read_only=True).read()["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": retained}
        return

    if operation in {"custody-reset-failed", "custody-reset-published-failed"}:
        calendar = root / "data/conversation-history"
        calendar.mkdir(parents=True, exist_ok=True)
        backup = tmp_path / "private-calendar-backup"
        def obstruct(line):
            if line == "/reset-confirmed":
                calendar.rename(backup)
                calendar.write_text("private fixture obstruction")
        try:
            _, replies = asyncio.run(_resident(root, executable, ["/reset-confirmed"],
                                                 before_command=obstruct, expected_exit=1))
            assert replies[0][-1]["type"] == "error", replies
            failure = json.loads(replies[0][-1]["error_text"])[-1]
            assert failure["event"] == "reset_failed" and not failure["ready"]
            durable = open_resident_journal(root, read_only=True).read()
            assert failure["published"] == postcommit_failure, failure
            if failure["published"]:
                assert durable["sequence"] == before["sequence"] + 1
                assert durable["modules"]["memory"]["payload"]["l1_turns"] == []
                assert durable["modules"]["execution"]["payload"]["result_snapshots"] == {
                    "refs": [reference], "pending_retirements": [identity]}
            else:
                assert durable == before
            assert path.read_bytes() == content and len(seen) == initial_requests + 1
        finally:
            if backup.exists():
                calendar.unlink()
                backup.rename(calendar)
        ready, replies = asyncio.run(_resident(root, executable, ["/status", "private after reset storage recovery"]))
        assert ready["checkpoint"] == durable["sequence"] + int(postcommit_failure) and replies[-1][-1]["type"] == "llm_done", replies
        restored = open_resident_journal(root, read_only=True).read()
        if postcommit_failure:
            assert restored["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": []}
            assert not path.exists()
        else:
            assert restored["modules"]["execution"]["payload"]["result_snapshots"] == durable["modules"]["execution"]["payload"]["result_snapshots"]
            assert path.read_bytes() == content
        return

    if operation == "custody-cleanup-failed":
        wrong = b"x" * len(content)
        def corrupt(line):
            if line == "/reset-confirmed":
                path.write_bytes(wrong)
        _, replies = asyncio.run(_resident(root, executable, ["/reset-confirmed"], before_command=corrupt, expected_exit=1))
        assert replies[0][-1]["type"] == "error", replies
        failure = json.loads(replies[0][-1]["error_text"])[-1]
        assert failure["event"] == "reset_failed" and failure["published"] and not failure["ready"]
        assert failure["snapshot_cleanup"]["requested"] == 1 and failure["snapshot_cleanup"]["confirmed"] == 0
        assert failure["snapshot_cleanup"]["physical_code"] != 0
        durable = open_resident_journal(root, read_only=True).read()
        assert durable["sequence"] == before["sequence"] + 1 and durable["modules"]["memory"]["payload"]["l1_turns"] == []
        assert durable["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": [reference], "pending_retirements": [identity]}
        assert path.read_bytes() == wrong and len(seen) == initial_requests + 1
        # A second cold attempt still refuses the substituted file; the
        # durable checkpoint remains unchanged until the original is restored.
        failed = subprocess.run(_command(executable, root), env=_environment(), input="", capture_output=True, text=True, timeout=30)
        assert failed.returncode != 0 and "restore" in failed.stdout + failed.stderr
        assert path.read_bytes() == wrong and open_resident_journal(root, read_only=True).read() == durable
        path.write_bytes(content)
        ready, replies = asyncio.run(_resident(root, executable, ["/status", "private after exact cleanup retry"]))
        assert ready["checkpoint"] == durable["sequence"] + 1 and replies[-1][-1]["type"] == "llm_done"
        assert not path.exists()
        recovered = open_resident_journal(root, read_only=True).read()
        assert recovered["sequence"] == durable["sequence"] + 4
        assert recovered["modules"]["execution"]["payload"]["result_snapshots"] == {"refs": []}
        assert len(seen) == initial_requests + 2 and content.decode() not in json.dumps(seen)
        return

    # Reset durably transfers history ownership into debt, then joins exact
    # physical retirement and acknowledgement. No Reset control submits a
    # model request; Compact has its own independent fixtures above.
    ready, replies = asyncio.run(_resident(root, executable, ["/reset-confirmed", "/status"]))
    assert ready["checkpoint"] == before["sequence"]
    assert [frames[-1]["type"] for frames in replies] == ["done", "done"], replies
    retired = operation != "custody-module-only"
    def event(frames, name):
        return next(json.loads(frame["text"].splitlines()[0]) for frame in frames
                    if frame.get("text", "").startswith("{") and json.loads(frame["text"].splitlines()[0])["event"] == name)
    reset, status = event(replies[0], "reset"), event(replies[1], "status")
    assert reset["published"] and reset["ready"] and reset["checkpoint"] == before["sequence"] + 1 + int(retired)
    assert reset.get("pending_snapshot_retirements", 0) == status.get("pending_snapshot_retirements", 0) == 0
    if retired:
        assert reset["snapshot_cleanup"]["requested"] == reset["snapshot_cleanup"]["confirmed"] == 1
        assert reset["snapshot_cleanup"]["code"] == 0 and reset["snapshot_cleanup"]["changed"]
    reset_state = open_resident_journal(root, read_only=True).read()
    assert reset_state["sequence"] == before["sequence"] + 1 + int(retired)
    assert reset_state["modules"]["memory"]["payload"]["l1_turns"] == []
    execution = reset_state["modules"]["execution"]["payload"]
    expected_snapshots = {"refs": ([reference] if not retired else []) + ([unbound] if unbound else [])}
    assert execution["result_snapshots"] == expected_snapshots
    assert execution["logical_execution"] == {"sessions": {}} and execution["turn_contexts"] == {}
    assert len(seen) == initial_requests + 1 and all(not body.get("tools") for body in seen)
    archive = list((root / "data/conversation-history").glob("*.jsonl"))
    assert archive and "private initial history" in "".join(path.read_text() for path in archive)
    # A new resident must keep the acknowledged inventory and not
    # resurrect the retired L1. Ordinary generation continues through
    # all three durable points without a second retirement transaction.
    ready, replies = asyncio.run(_resident(root, executable, ["/status", "private after reset with acknowledgement"]))
    assert ready["checkpoint"] == reset_state["sequence"]
    assert replies[0][-1]["type"] == "done" and replies[1][-1]["type"] == "llm_done"
    assert event(replies[0], "status").get("pending_snapshot_retirements", 0) == 0
    assert len(seen) == initial_requests + 2 and all(not body.get("tools") for body in seen)
    assert content.decode() not in json.dumps(seen) and "closed-result" not in json.dumps(seen[-1])
    after = open_resident_journal(root, read_only=True).read()
    assert after["sequence"] == reset_state["sequence"] + 3
    assert len(after["modules"]["memory"]["payload"]["l1_turns"]) == 1
    assert after["modules"]["execution"]["payload"]["result_snapshots"] == expected_snapshots
    if retired:
        assert not path.exists()
    else:
        assert path.read_bytes() == content
    if unbound:
        assert unbound_path.read_bytes() == b"unbound managed record"


@pytest.mark.parametrize("shape,operation", [("anthropic_messages", "jpeg")])
def test_compact_multimodal_long_history(tmp_path, historical_provider, shape, operation):
    """Replay the failing history shape with synthetic data and no real model traffic."""
    root = tmp_path / "r"
    url, seen = historical_provider
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET supports_vision=1,supports_tools=1,wire_shape=?,"
                           "input_modalities_blob=?,context_window=262144", (shape, json.dumps(["text", "image"])))
    executable = _build() / "pal-native"
    _run(executable, root, "private seed\n/quit\n")
    _, replies = asyncio.run(_resident(root, executable, ["/compact", *(f"turn {i}" for i in range(40))]))
    assert replies[0][-1]["type"] == "done"
    assert all(reply[-1]["type"] == "llm_done" for reply in replies[1:])
    journal = open_resident_journal(root)
    checkpoint = journal.read()
    turns = checkpoint["modules"]["memory"]["payload"]["l1_turns"]
    assert len(turns) == 41 and turns[0]["turn_id"] == "compact-summary"
    execution = checkpoint["modules"]["execution"]["payload"]
    exchange = _legacy_fixture(tmp_path, execution["logical_execution"], shape)["raw"]
    for i, turn in enumerate(turns[1:]):
        messages = turn["messages"]
        if i == 7:
            user = next(m for m in messages if m["role"] == "user")
            user["parts"].append({"kind": "image", "source": "data:image/jpeg;base64,/9j/2Q==", "media_type": "image/jpeg"})
        for j in range(10 + i % 2):
            key = f"pair-{i}-{j}"
            pair = json.loads(json.dumps(exchange).replace("closed-result", key))
            for message in pair:
                message["message_id"] += "-" + key
            messages[-1:-1] = pair
    assert journal.save(checkpoint)
    journal.close()
    seen.clear()
    _, replies = asyncio.run(_resident(root, executable, ["/compact", "/compact"]))
    assert replies[0][-1]["type"] == "done", replies[0]
    assert replies[1][-1]["type"] == "done", replies[1]
    assert "already compacted" in json.dumps(replies[1])
    saved = open_resident_journal(root, read_only=True).read()
    _, replies = asyncio.run(_resident(root, executable, ["/compact"]))
    assert replies[0][-1]["type"] == "done", replies[0]
    assert open_resident_journal(root, read_only=True).read()["sequence"] == saved["sequence"]
    _, replies = asyncio.run(_resident(root, executable, ["continue after compact"]))
    assert replies[0][-1]["type"] == "llm_done"
    compact, successor = seen
    bodies = [block for m in compact["messages"] for block in m["content"] if isinstance(block, dict)]
    assert sum(b["type"] == "tool_use" for b in bodies) == 420
    assert sum(b["type"] == "tool_result" for b in bodies) == 420
    assert sum(b["type"] == "image" for b in bodies) == 1
    assert "Private left summary." in json.dumps(successor)
    assert "pair-39-10" not in json.dumps(successor)
