"""Loopback contracts for the two item/step-oriented native shape images."""
from __future__ import annotations

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import threading

import pytest

from pal.llm.ir import WireShape
from pal.llm.serde import request_to_payload, response_to_payload
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext, _JSONFrame
from tests.isolated_demo.developer.test_native_model_service import request


def item(text: str, identity: str, gemini: bool) -> dict:
    if gemini:
        return {"type": "model_output", "id": identity, "content": [{"type": "text", "text": text}]}
    return {"type": "message", "id": identity, "role": "assistant", "status": "completed",
            "content": [{"type": "output_text", "text": text, "annotations": []}]}


def envelope(gemini: bool, *, status="completed", output=None) -> dict:
    if output is None:
        output = [item("native ", "item-a", gemini), item("继续", "item-b", gemini)]
    if gemini:
        return {"id": "generation", "model": "offline", "status": status, "steps": output,
                "usage": {"total_input_tokens": 10, "total_cached_tokens": 4, "total_output_tokens": 3,
                          "total_thought_tokens": 0}}
    return {"id": "generation", "model": "offline", "status": status, "output": output,
            **({"incomplete_details": {"reason": "max_output_tokens"}} if status == "incomplete" else {}),
            "usage": {"input_tokens": 10, "input_tokens_details": {"cached_tokens": 4},
                      "output_tokens": 3, "output_tokens_details": {"reasoning_tokens": 0}}}


def events(gemini: bool, *, status="completed", final=True) -> list[dict]:
    response = envelope(gemini, status=status)
    if gemini:
        start = {"id": "generation", "model": "offline", "status": "in_progress",
                 "usage": {"total_input_tokens": 10, "total_cached_tokens": 4}}
        result = [{"event_type": "interaction.created", "interaction": start}]
        for index, (text, identity) in enumerate((("native ", "item-a"), ("继续", "item-b"))):
            result.extend([
                {"event_type": "step.start", "index": index, "step": {"type": "model_output", "id": identity}},
                {"event_type": "step.delta", "index": index, "delta": {"type": "text", "text": text}},
                {"event_type": "step.stop", "index": index},
            ])
        response["usage"] = {"total_output_tokens": 3, "total_thought_tokens": 0}
        if not final:
            response.pop("steps")
        result.append({"event_type": "interaction.completed", "interaction": response})
        return result
    start = {"id": "generation", "model": "offline", "status": "in_progress", "output": [],
             "usage": {"input_tokens": 10, "input_tokens_details": {"cached_tokens": 4}}}
    result = [{"type": "response.created", "response": start}]
    for index, (text, identity) in enumerate((("native ", "item-a"), ("继续", "item-b"))):
        prefix = {"output_index": index, "item_id": identity}
        block = {"type": "output_text", "text": text, "annotations": []}
        result.extend([
            {"type": "response.output_item.added", "output_index": index,
             "item": {"type": "message", "role": "assistant", "status": "in_progress", "id": identity, "content": []}},
            {"type": "response.content_part.added", **prefix, "content_index": 0, "part": {**block, "text": ""}},
            {"type": "response.output_text.delta", **prefix, "content_index": 0, "delta": text},
            {"type": "response.output_text.done", **prefix, "content_index": 0, "text": text},
            {"type": "response.content_part.done", **prefix, "content_index": 0, "part": block},
            {"type": "response.output_item.done", **prefix, "item": item(text, identity, False)},
        ])
    response["usage"] = {"output_tokens": 3, "output_tokens_details": {"reasoning_tokens": 0}}
    if not final:
        response.pop("output")
    result.append({"type": "response.completed" if status == "completed" else "response.incomplete",
                   "response": response})
    return result



def add_response_phases(frames, *, final_only=False):
    """The real Responses message envelope may label commentary/final answer."""
    phases = ("commentary", "final_answer")
    for frame in frames:
        value = frame.get("item")
        if value is not None and not (final_only and frame["type"] == "response.output_item.added"):
            value["phase"] = phases[frame["output_index"]]
        output = frame.get("response", frame).get("output", ())
        for index, value in enumerate(output):
            value["phase"] = phases[index]



def apply_response_refusal(frames):
    """A refusal is visible text, but its replay discriminator stays refusal."""
    def convert(block):
        return {"type": "refusal", "refusal": block["text"]}

    for frame in frames:
        if frame.get("output_index") == 1:
            if "part" in frame:
                frame["part"] = convert(frame["part"])
            if frame.get("type") == "response.output_text.delta":
                frame["type"] = "response.refusal.delta"
            elif frame.get("type") == "response.output_text.done":
                frame["type"] = "response.refusal.done"
                frame["refusal"] = frame.pop("text")
            if frame.get("item", {}).get("content"):
                frame["item"]["content"] = [convert(x) for x in frame["item"]["content"]]
        output = frame.get("response", frame).get("output", ())
        if len(output) > 1:
            output[1]["content"] = [convert(x) for x in output[1]["content"]]


def add_response_text_metadata(frames):
    # Known non-executable metadata remains exact raw replay envelope evidence.
    def decorate(part):
        part["annotations"] = [{"type": "url_citation", "url": "https://example.invalid/source",
                                "title": "fixture", "start_index": 0, "end_index": 1}]
        part["logprobs"] = [{"token": "n", "bytes": [110], "logprob": -0.1, "top_logprobs": []}]

    for frame in frames:
        if frame.get("type") == "response.content_part.done" and frame["output_index"] == 0:
            decorate(frame["part"])
        if frame.get("output_index") == 0 and frame.get("item", {}).get("content"):
            decorate(frame["item"]["content"][0])
        output = frame.get("response", frame).get("output", ())
        if output:
            decorate(output[0]["content"][0])


def remove_item_ids(frames, gemini):
    for frame in frames:
        frame.pop("item_id", None)
        item = frame.get("step" if gemini else "item")
        if item is not None:
            item.pop("id", None)
        response = frame.get("interaction" if gemini else "response", {})
        for value in response.get("steps" if gemini else "output", []):
            value.pop("id", None)


@pytest.fixture
def build():
    value = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not value:
        pytest.skip("native model module build not supplied")
    return Path(value).resolve()


def run_driver(build, port, mode, *, gemini=False, swap=False):
    shape = "gemini_interactions" if gemini else "openai_response"
    replacement = "gemini_interactions" if swap else "anthropic_messages"
    return subprocess.run([str(build / "native_model_service_driver"), str(build / f"pal_model_{shape}.so"),
                           str(build / f"pal_model_{replacement}.so"), f"http://127.0.0.1:{port}/v1", mode],
                          input=json.dumps(request_to_payload(request())), text=True, capture_output=True, timeout=15)


ITEM_CASES = (
    "success", "terminal_only", "raw_sse", "no_final_items", "length", "json", "error", "json_error",
    "cancel", "marker_cancel", "truncated", "mismatch_malformed", "advanced_malformed", "bad_index_malformed",
    "late_delta_malformed", "boundary_malformed", "identity_malformed", "no_ids",
)


@pytest.mark.parametrize("gemini,case", [
    pytest.param(gemini, case, id=f"{case}-{'gemini' if gemini else 'responses'}")
    for gemini in (False, True) for case in ITEM_CASES
] + [pytest.param(True, "empty_length", id="empty_length-gemini"),
     pytest.param(False, "empty_length", id="empty_length-responses"),
     pytest.param(False, "sequence_malformed", id="sequence_malformed-responses"),
     *(pytest.param(True, case, id=f"{case}-gemini") for case in (
         "progress_flat", "progress_id_malformed", "progress_status_malformed", "progress_ambiguous_malformed",
     )),
     *(pytest.param(False, case, id=f"{case}-responses") for case in (
         "phase", "phase_final_only", "phase_malformed", "phase_type_malformed", "phase_conflict_malformed", "refusal", "refusal_kind_malformed", "text_metadata",
     ))])
def test_native_items(build, gemini, case):
    seen = []
    release = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            assert self.path == ("/v1/interactions" if gemini else "/v1/responses")
            assert self.headers["X-Arbitrary"] == "one"
            if gemini:
                assert self.headers["api-revision"] == "2026-05-20"
            if not body.get("stream") or case in {"json", "json_error"}:
                value = envelope(gemini)
                if case in {"phase", "phase_final_only"}:
                    add_response_phases([value])
                if case == "refusal":
                    apply_response_refusal([value])
                if case == "text_metadata":
                    add_response_text_metadata([value])
                if case == "json_error":
                    value = {"status": "failed", "error": {"code": "offline_limit"}}
                data = json.dumps(value, ensure_ascii=False).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            assert self.headers["Accept"] == "text/event-stream"
            frames = events(gemini, status="incomplete" if case == "length" else "completed",
                            final=case != "no_final_items")
            if case == "empty_length":
                frames = ([{"event_type": "interaction.completed", "interaction": envelope(True, status="incomplete", output=[])}]
                          if gemini else [{"type": "response.incomplete", "response": envelope(False, status="incomplete", output=[])}])
            elif case == "raw_sse":
                frames = [envelope(gemini)]
            elif case == "terminal_only":
                terminal = frames[-1]
                terminal["interaction" if gemini else "response"] = envelope(gemini)
                frames = [terminal]
            elif case in {"cancel", "truncated", "error"}:
                frames = frames[:3 if gemini else 4]
                if case == "error":
                    frames.append({"event_type" if gemini else "type": "error", "error": {"code": "offline_limit"}})
            elif case == "mismatch_malformed":
                final = frames[-1]["interaction" if gemini else "response"]
                final["steps" if gemini else "output"][-1] = item("forged", "item-b", gemini)
            elif case == "advanced_malformed":
                frames = frames[:1] + ([{"event_type": "step.start", "index": 0, "step": {"type": "unknown_artifact"}}] if gemini
                    else [{"type": "response.output_item.added", "output_index": 0, "item": {"type": "web_search_call", "id": "bad"}}])
            elif case == "bad_index_malformed":
                frames[2 if gemini else 3]["index" if gemini else "content_index"] = 9
            elif case == "late_delta_malformed":
                frames.insert(4 if gemini else 5, dict(frames[2 if gemini else 3]))
            elif case == "boundary_malformed":
                final = frames[-1]["interaction" if gemini else "response"]
                first = final["steps" if gemini else "output"][0]
                typ = "text" if gemini else "output_text"
                first["content"] = [{"type": typ, "text": "native"}, {"type": typ, "text": " "}]
            elif case == "identity_malformed":
                frames[-1]["interaction" if gemini else "response"]["id"] = "different-generation"
            elif case == "sequence_malformed":
                frames[2]["sequence_number"] = frames[3]["sequence_number"] = 2
            elif case == "no_ids":
                remove_item_ids(frames, gemini)
            elif case.startswith("progress"):
                progress = {"event_type": "interaction.status_update", "interaction_id": "generation", "status": "in_progress"}
                if case == "progress_id_malformed":
                    progress["interaction_id"] = "foreign"
                elif case == "progress_status_malformed":
                    progress["status"] = "unknown"
                elif case == "progress_ambiguous_malformed":
                    progress["interaction"] = {"id": "foreign"}
                frames.insert(1, progress)
            elif case.startswith("refusal"):
                apply_response_refusal(frames)
                if case == "refusal_kind_malformed":
                    next(f for f in frames if f.get("type") == "response.refusal.delta")["type"] = "response.output_text.delta"
            elif case == "text_metadata":
                add_response_text_metadata(frames)
            elif case.startswith("phase"):
                add_response_phases(frames, final_only=case == "phase_final_only")
                if case == "phase_malformed":
                    frames[1]["item"]["phase"] = "unknown"
                elif case == "phase_type_malformed":
                    frames[1]["item"]["phase"] = 42
                elif case == "phase_conflict_malformed":
                    frames[6]["item"]["phase"] = "final_answer"
            payloads = [f"data: {json.dumps(frame, ensure_ascii=False)}\n\n".encode() for frame in frames]
            hold = case != "truncated"
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            if hold:
                self.send_header("Transfer-Encoding", "chunked")
            else:
                self.send_header("Content-Length", str(sum(map(len, payloads))))
            self.end_headers()
            try:
                for frame in payloads:
                    for i in range(0, len(frame), 13):
                        part = frame[i:i+13]
                        self.wfile.write(f"{len(part):x}\r\n".encode() + part + b"\r\n" if hold else part)
                    self.wfile.flush()
                if hold:
                    release.wait(12)
                    self.wfile.write(b"0\r\n\r\n")
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        mode = f"stream_{'gemini' if gemini else 'responses'}_{case}"
        result = run_driver(build, server.server_port, mode, gemini=gemini)
        assert result.returncode == 0, (result.stdout, result.stderr)
        rows = json.loads(result.stdout)
        shape = WireShape.GEMINI_INTERACTIONS if gemini else WireShape.OPENAI_RESPONSE
        expected = codec_for_shape(shape).encode(request(), ShapeContext(shape, "endpoint", "offline")).payload
        expected["stream"] = True
        assert seen[0] == expected
        if case not in {"success", "terminal_only", "raw_sse", "no_final_items", "length", "json", "empty_length", "no_ids", "phase", "phase_final_only", "progress_flat", "refusal", "text_metadata"}:
            assert not rows and len(seen) == 1
            return
        assert len(rows) == 1 and len(seen) == 2
        row = rows[0]
        response = row["response"]
        if case == "empty_length":
            assert response["finish_reason"] == "length"
            assert response["message"]["parts"] == []
            assert response["message"]["replay"] is None
            assert response["message"]["metadata"]["committed_items"] == []
            assert not row["observations"]
            assert seen[1]["input"] == seen[0]["input"]
            return
        assert response["message"]["parts"] == [{"kind": "text", "text": "native 继续"}]
        assert response["finish_reason"] == ("length" if case == "length" else "stop")
        assert response["provider_generation_id"] == "generation"
        assert response["returned_model"] == "offline"
        assert response["usage"]["input_tokens"] == 10
        assert response["usage"]["cached_input_tokens"] == 4
        assert response["usage"]["uncached_input_tokens"] == 6
        assert response["usage"]["output_tokens"] == 3
        assert response["usage"]["reasoning_tokens_reported"]
        expected_envelope = envelope(gemini)
        if case in {"phase", "phase_final_only"}:
            add_response_phases([expected_envelope])
        if case == "refusal":
            apply_response_refusal([expected_envelope])
        if case == "text_metadata":
            add_response_text_metadata([expected_envelope])
        expected_items = expected_envelope["steps" if gemini else "output"]
        ids = ("item-a", "item-b")
        if case == "no_ids":
            for value in expected_items:
                value.pop("id")
            ids = ("stream-message:0", "stream-message:1")
        assert response["message"]["replay"]["payload"] == {"steps" if gemini else "output": expected_items}
        assert seen[1]["input"][-2:] == expected_items
        assert response["message"]["metadata"]["committed_items"] == [
            {"item_id": x, "item_kind": "message"} for x in ids]
        assert row["observations"] == ([] if case in {"terminal_only", "raw_sse", "json"} else [
            {"text": "native "}, {"item_id": ids[0]}, {"text": "继续"}, {"item_id": ids[1]}])
        # Differential semantic comparison against the existing Python codec,
        # using precisely the same offline provider evidence. Local response
        # IDs are intentionally distinct, raw counter map order is irrelevant.
        frames = events(gemini, status="incomplete" if case == "length" else "completed",
                        final=case != "no_final_items")
        if case in {"json", "raw_sse"}:
            frames = [envelope(gemini)]
        elif case == "terminal_only":
            frames = [frames[-1]]
            frames[0]["interaction" if gemini else "response"] = envelope(gemini)
        if case == "no_ids":
            remove_item_ids(frames, gemini)
        if case in {"phase", "phase_final_only"}:
            add_response_phases(frames, final_only=case == "phase_final_only")
        if case == "progress_flat":
            frames.insert(1, {"event_type": "interaction.status_update", "interaction_id": "generation", "status": "in_progress"})
        if case == "refusal":
            apply_response_refusal(frames)
        if case == "text_metadata":
            add_response_text_metadata(frames)
        updates = list(codec_for_shape(shape).decode(
            [_JSONFrame(i, frame) for i, frame in enumerate(frames)], ShapeContext(shape, "endpoint", "offline")))
        reference = response_to_payload(updates[-1].response)
        for name in ("finish_reason", "provider_generation_id", "returned_model"):
            assert response[name] == reference[name]
        if case == "no_ids":
            # The reference creates its own message id, so normalize only
            # the declared local fallback identity; provider IDs never
            # receive this normalization.
            local = reference["message"]["message_id"]
            for commit in reference["message"]["metadata"]["committed_items"]:
                commit["item_id"] = commit["item_id"].replace(local + ":", "stream-message:", 1)
        for name in ("parts", "state", "replay", "metadata"):
            assert response["message"][name] == reference["message"][name]
        for name in ("input_tokens", "cached_input_tokens", "uncached_input_tokens", "output_tokens",
                     "reasoning_tokens", "reasoning_tokens_reported", "input_accounting", "final"):
            assert response["usage"][name] == reference["usage"][name]
        assert dict(response["usage"]["raw_counters"]) == dict(reference["usage"]["raw_counters"])
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_item_shape_replacement(build):
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(self.path)
            self.rfile.read(int(self.headers["Content-Length"]))
            data = b"".join(f"data: {json.dumps(event)}\n\n".encode()
                            for event in events(self.path.endswith("/interactions")))
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        result = run_driver(build, server.server_port, "stream_responses_gemini_swap", swap=True)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert set(seen) == {"/v1/responses", "/v1/interactions"}
        rows = json.loads(result.stdout)
        assert [row["message"]["message_id"] for row in rows] == ["old-message", "new-message"]
        assert all(row["message"]["parts"][0]["text"] == "native 继续" for row in rows)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)
