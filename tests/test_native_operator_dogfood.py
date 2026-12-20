"""Human control smoke over the real private socket and native provider path.

The fake provider is local, but the model image receives real endpoint identity
and its normal strategy policy. Only the final transport destination is
redirected; no production credentials or network calls are used.
"""
from __future__ import annotations

import asyncio
import json
import os
import re
import signal
import sys
import threading
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from uuid import uuid4

import pytest

from tests.legacy_host.service import compose_runtime
from pal.channel.endpoints.socket_protocol import read_socket_message
from pal.llm import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.continuity_compaction import CONTINUITY_FIELDS
from pal.llm.native_model_service import NativeModelHost
from tests.legacy_runtime_app import PalRuntimeApp
from pal.tty.session import SocketSession
from pal.wizard import WizardService
from tests.test_native_live_bridge import native_module  # noqa: F401


class OperatorProvider:
    def __init__(self, *, first_tool: str | None = None, second_fault: str | None = None,
                 discovery_queries: tuple[dict, ...] = (), discovery_tool: str = "search_tools",
                 first_gate: tuple[threading.Event, threading.Event] | None = None):
        assert second_fault in {None, "reject", "disconnect"}
        self.requests: list[tuple[str, dict]] = []
        self.responses: list[dict] = []
        self.heartbeats = 0
        owner = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                owner.requests.append((self.path, request))
                number = len(owner.requests)
                if first_gate and number == 1:
                    entered, release = first_gate
                    entered.set()
                    assert release.wait(30), "provider was never released"
                fault = second_fault if number == 2 and self.path.endswith("/responses") else None
                if fault == "reject":
                    wire = json.dumps({"error": {"message": "fixture invalid request",
                                                "type": "invalid_request_error", "code": "invalid_value"}}).encode()
                    self.send_response(400)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(wire)))
                    self.end_headers()
                    self.wfile.write(wire)
                    return
                model = request.get("model", "")
                raw = json.dumps(request, ensure_ascii=False)
                compact = ("<compact_source" in raw or "The final visible JSON checkpoint" in raw)
                text = json.dumps({"schema": "pal.compaction.continuity.v1", "kind": "pal",
                    "summary": {"summary": "fixture continuity after model handoff"},
                    "continuity": {field: [] for field in CONTINUITY_FIELDS}, "memory_candidates": []}) if compact else f"fixture reply {number}"
                usage = {"input_tokens": 120, "output_tokens": 15}
                if self.path.endswith(("/input_tokens", "/count_tokens", ":countTokens")):
                    response = {"input_tokens": 120, "total_tokens": 120, "totalTokens": 120}
                elif self.path.endswith("/responses"):
                    reasoning = [] if compact else [{"type": "reasoning", "id": f"reason_{number}",
                        "encrypted_content": f"opaque-fixture-{number}", "summary": []}]
                    response = {"id": f"resp_{number}", "object": "response", "model": model, "status": "completed",
                        "output": [*reasoning, {"type": "message", "id": f"msg_{number}", "role": "assistant", "status": "completed",
                                    "content": [{"type": "output_text", "text": text, "annotations": []}]}], "usage": usage}
                    if discovery_queries and number == 1:
                        response["output"] = [*reasoning, *(
                            {"type": "function_call", "id": f"fc_search_{i}", "call_id": f"call_search_{i}",
                             "name": discovery_tool, "arguments": json.dumps(query), "status": "completed"}
                            for i, query in enumerate(discovery_queries)
                        )]
                    elif first_tool and number == 1:
                        response["output"][-1] = {
                            "type": "function_call", "id": "fc_inventory", "call_id": "call_inventory",
                            "name": first_tool, "arguments": "{}", "status": "completed",
                        }
                elif self.path.endswith("/messages"):
                    thinking = [] if compact else [{"type": "thinking", "thinking": "fixture thought",
                        "signature": f"fixture-signature-{number}"}]
                    response = {"id": f"msg_{number}", "type": "message", "model": model, "role": "assistant",
                        "content": [*thinking, {"type": "text", "text": text}], "stop_reason": "end_turn", "usage": usage}
                elif self.path.endswith("/chat/completions"):
                    response = {"id": f"chat_{number}", "object": "chat.completion", "model": model,
                        "choices": [{"index": 0, "message": {"role": "assistant", "content": text,
                                      "reasoning_content": "fixture reasoning"}, "finish_reason": "stop"}],
                        "usage": {"prompt_tokens": 120, "completion_tokens": 15}}
                elif self.path.endswith("/interactions"):
                    thought = [] if compact else [{"type": "thought", "signature": "Zml4dHVyZQ==", "summary": []}]
                    response = {"id": f"interaction_{number}", "model": model, "status": "completed",
                        "steps": [*thought, {"type": "model_output", "content": [{"type": "text", "text": text}]}],
                        "usage": {"total_input_tokens": 120, "total_output_tokens": 15}}
                else:
                    self.send_error(400, "unexpected fixture operation")
                    return
                owner.responses.append(response)
                content_type = "application/json"
                wire = json.dumps(response).encode()
                if self.path.endswith("/responses") and request.get("stream"):
                    # Production capture: three semantic events, then a
                    # transport keepalive while opaque reasoning is open.
                    start = {**response, "status": "in_progress", "output": [], "usage": None}
                    events = [{"type": "response.created", "response": start},
                              {"type": "response.in_progress", "response": start}]
                    for ix, item in enumerate(response["output"]):
                        identity = {"output_index": ix, "item_id": item["id"]}
                        opened = ({**item, "content": [], "status": "in_progress"}
                                  if item["type"] == "message"
                                  else {key: value for key, value in item.items() if key != "encrypted_content"})
                        if item["type"] == "function_call":
                            opened = {**item, "arguments": "", "status": "in_progress"}
                        events.append({"type": "response.output_item.added", "output_index": ix, "item": opened})
                        events.append({"type": "keepalive", "sequence_number": 3})
                        owner.heartbeats += 1
                        if item["type"] == "message":
                            part = item["content"][0]
                            block = {**identity, "content_index": 0}
                            events.extend([
                                {"type": "response.content_part.added", **block, "part": {**part, "text": ""}},
                                {"type": "response.output_text.delta", **block, "delta": part["text"]},
                                {"type": "response.output_text.done", **block, "text": part["text"]},
                                {"type": "response.content_part.done", **block, "part": part},
                            ])
                        elif item["type"] == "function_call":
                            events.extend([
                                {"type": "response.function_call_arguments.delta", **identity, "delta": item["arguments"]},
                                {"type": "response.function_call_arguments.done", **identity, "arguments": item["arguments"]},
                            ])
                        events.append({"type": "response.output_item.done", "output_index": ix, "item": item})
                    events.append({"type": "response.completed", "response": response})
                    # Semantic sequence is independent of heartbeat counters.
                    semantic = 0
                    for event in events:
                        if event["type"] != "keepalive":
                            event["sequence_number"] = semantic
                            semantic += 1
                    wire = b"".join(
                        f"event: {event['type']}\ndata: {json.dumps(event)}\n\n".encode() for event in events
                    )
                    content_type = "text/event-stream"
                self.send_response(200)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", str(len(wire)))
                self.end_headers()
                if fault == "disconnect":
                    # The client has received reasoning and a complete item but no terminal.
                    wire = wire[:wire.index(b"event: response.completed")]
                    self.close_connection = True
                self.wfile.write(wire)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    @property
    def url(self):
        return f"http://127.0.0.1:{self.server.server_port}/v1"

    def close(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()


@pytest.mark.parametrize("native_core", [False, True], ids=["python-oracle", "native"])
def test_private_native_operator_think_and_model_switch(native_module, tmp_path, monkeypatch, native_core):
    from tests.legacy_host.native_profile import _PILOTS
    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)
    monkeypatch.setenv("PAL_OPERATOR_FIXTURE_KEY", "synthetic-local-key")
    fixture = OperatorProvider()
    timeout_scale = max(1.0, float(os.environ.get("PAL_DOGFOOD_TIMEOUT_SCALE", "1")))
    root = tmp_path / "runtime"
    prepare = NativeModelHost.prepare_endpoint_plan

    def redirect(self, config):
        assert config.base_url.startswith("https://")
        return prepare(self, replace(config, base_url=fixture.url))

    monkeypatch.setattr(NativeModelHost, "prepare_endpoint_plan", redirect)
    from pal.llm.http_transport import SDKJSONTransport
    frames = SDKJSONTransport.frames
    def redirect_sdk(self, request):
        assert not native_core, "strict native path entered portable SDK"
        assert request.base_url.startswith("https://")
        return frames(self, replace(request, base_url=fixture.url))
    monkeypatch.setattr(SDKJSONTransport, "frames", redirect_sdk)

    async def run():
        wizard = WizardService()
        provisioned = wizard.provision_stub_runtime(root)
        repository = LLMEndpointRepository()
        stub = repository.get("stub-stub-model")
        stub.enabled = False
        stub.save()
        # Real routing identities and real strategy, only I/O is loopback.
        settings = RuntimeSettingRepository()
        sources = [
            ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1"),
            ("anthropic", "claude-opus-5.5", "anthropic_messages", "https://api.anthropic.com"),
            ("zai", "glm-5.4", "openai_completion", "https://api.z.ai/api/paas/v4"),
            ("google", "gemini-4-carbon", "gemini_interactions", "https://generativelanguage.googleapis.com/v1beta"),
        ]
        for provider, model, shape, url in sources:
            levels = ["low", "high", "max"] if provider == "zai" else ["low", "medium", "high"]
            caps = {"prompt_cache": {"enabled": False}}
            if provider == "google":
                caps["continuation_mode"] = "full"
            from tests.declared_endpoint_policy import migrated
            caps = migrated(model, shape, url, caps, window=200_000,
                            levels=levels if shape in ("openai_response", "anthropic_messages") else None)
            if shape == "anthropic_messages":
                caps["strategy_options"]["always_adaptive"] = True
            repository.upsert(endpoint_id=f"{provider}-{model}", provider=provider, model_id=model,
                display_name=model, wire_shape=shape, transport="http", base_url=url,
                auth_kind="api_key_ref", credential_ref="PAL_OPERATOR_FIXTURE_KEY", context_window=200_000,
                max_output_tokens=8192, thinking_levels_blob=levels,
                default_thinking_level="low", supports_tools=True, supports_streaming=shape == "openai_response",
                supports_vision=False, input_modalities_blob=["text"], output_modalities_blob=["text"],
                priority=0, enabled=True, capabilities_blob=caps)
        settings.set_active_llm_endpoint_id("openai-gpt-6.2-sol")
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=native_core)
        assert handle.native_profile.model_required == native_core
        app = PalRuntimeApp(handle)
        task = asyncio.create_task(app.run(), name="private.native.operator")
        session = None
        completed = False

        async def idle():
            async with asyncio.timeout(15 * timeout_scale):
                while True:
                    if task.done():
                        task.result()
                    if native_core:
                        view = handle.core.bridge.snapshot()
                        if (handle.core._started and view["serving"] and view["phase"] == "idle"
                                and not view["pending_users"] and not view["owner_work_active"]
                                and not view["source_scan_pending"]):
                            return
                    elif not handle.core.inspect_core_snapshot().active_turns:
                        return
                    await asyncio.sleep(.02)

        async def cli(text):
            proc = await asyncio.create_subprocess_exec(sys.executable, "-m", "pal.main", "client",
                "--runtime-root", str(root), "--message", text,
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=os.environ.copy())
            try:
                out, err = await asyncio.wait_for(proc.communicate(), 20 * timeout_scale)
            except BaseException:
                proc.kill()
                await proc.wait()
                raise
            assert proc.returncode == 0, (out, err)
            assert b"[llm-error]" not in err and b"[error]" not in err, (out, err)
            await idle()
            return out.decode()

        async def socket_command(text):
            request = await session.send(text)
            async with asyncio.timeout(30 * timeout_scale):
                frames = [value async for value in session.stream_response(request)]
            assert not any(frame.get("type") in {"error", "llm_error"} for frame in frames), frames
            await idle()
            return frames

        try:
            async with asyncio.timeout(15 * timeout_scale):
                while not (root / "pal.sock").is_socket() or (native_core and not handle.core._started):
                    if task.done():
                        task.result()
                    await asyncio.sleep(.02)
            # Real history owner closes a completed local tool exchange
            # without a further assistant generation. The next public
            # socket turn must be admitted with that frozen history.
            from pal.llm.ir import LLMMessageIR, MessageRole
            from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
            memory = handle.memory_service
            prior = "dogfood-closed-tool"
            memory.begin_l1_turn(prior, user_text="Previous fixture inspection")
            memory.upsert_l1_assistant(prior, LLMMessageIR(MessageRole.ASSISTANT,
                (ToolCallIR("dogfood-closed-call", "call_tool", {"name": "fixture_read_only", "args": {}}),)))
            memory.append_l1_tool_result(prior, ToolResultIR("dogfood-closed-call", "call_tool", "fixture result"))
            closed = memory.settle_l1_turn(prior)
            assert closed.messages[-1].semantic_kind == "runtime_generated_closure"
            assert closed.messages[-1].metadata == {"pal_authored": True}
            if native_core:
                assert memory.history.native_projection_batch(closed) is not None
            assert "fixture reply" in await cli("Please greet me.")
            assert "Tool interaction closed without a further assistant reply." in json.dumps(fixture.requests[-1][1])
            assert fixture.heartbeats >= 1, "Responses dogfood did not exercise SSE keepalive"
            before = len(fixture.requests)
            assert "updated to high" in await cli("/think high")
            assert len(fixture.requests) == before
            assert "fixture reply" in await cli("Now follow up with a second answer.")
            requests = [value for path, value in fixture.requests if path.endswith("/responses")]
            assert len(requests) >= 2
            assert requests[-1]["reasoning"]["effort"] == requests[0]["reasoning"]["effort"] == "low"
            assert {"type": "configuration_update", "reasoning": {"effort": "high"}} in requests[-1]["input"]
            first_reasoning = next(item for response in fixture.responses if response.get("model") == "gpt-6.2-sol"
                                   for item in response["output"] if item["type"] == "reasoning")
            assert first_reasoning in requests[-1]["input"]
            assert "updated to medium" in await cli("/think medium")
            assert "fixture reply" in await cli("And another follow-up.")
            requests = [value for path, value in fixture.requests if path.endswith("/responses")]
            updates = [x for x in requests[-1]["input"] if x.get("type") == "configuration_update"]
            assert updates == [{"type": "configuration_update", "reasoning": {"effort": "high"}},
                               {"type": "configuration_update", "reasoning": {"effort": "medium"}}]
            assert first_reasoning in requests[-1]["input"]
            prefix_end = next(index + 1 for index, item in enumerate(requests[0]["input"])
                              if "Please greet me." in json.dumps(item))
            assert requests[-1]["input"][:prefix_end] == requests[0]["input"][:prefix_end]
            assert requests[-1]["tools"] == requests[0]["tools"]

            reader, writer = await asyncio.open_unix_connection(str(root / "pal.sock"))
            session = SocketSession(reader, writer, read_message=read_socket_message, request_id_factory=uuid4)
            async def switch(target):
                frames = await socket_command(f"/model {target}")
                panel = json.dumps(frames)
                token = re.search(r"model_[0-9a-f]{12}", panel)
                assert token, panel
                frames = await socket_command(f"/model confirm {token[0]}")
                assert "/model think" in json.dumps(frames)
                frames = await socket_command(f"/model think {token[0]} low")
                assert settings.get_active_llm_endpoint_id() == target, frames
                assert "fixture reply" in await cli(f"Say hello after switching to {target}.")

            def latest(model, path_suffix):
                return [body for path, body in fixture.requests
                        if path.endswith(path_suffix) and body.get("model") == model][-1]

            await switch("anthropic-claude-opus-5.5")
            assert latest("claude-opus-5.5", "/messages")["output_config"]["effort"] == "low"
            assert "updated to high" in await cli("/think high")
            assert "fixture reply" in await cli("Follow up on Claude.")
            claude = latest("claude-opus-5.5", "/messages")
            assert claude["output_config"]["effort"] == "low"
            assert any(m.get("role") == "system" and m.get("output_config", {}).get("effort") == "high"
                       for m in claude["messages"])
            first_thinking = next(item for response in fixture.responses if response.get("model") == "claude-opus-5.5"
                                  for item in response["content"] if item["type"] == "thinking")
            assert any(isinstance(m.get("content"), list) and first_thinking in m["content"]
                       for m in claude["messages"])

            await switch("zai-glm-5.4")
            assert latest("glm-5.4", "/chat/completions")["reasoning_effort"] == "low"
            assert "after the next successful compact" in await cli("/think high")
            assert "fixture reply" in await cli("Follow up before compaction.")
            assert latest("glm-5.4", "/chat/completions")["reasoning_effort"] == "low"
            compact = await cli("/compact")
            assert "did not complete" not in compact and "failed" not in compact.lower(), compact
            assert "fixture reply" in await cli("Follow up after compaction.")
            assert latest("glm-5.4", "/chat/completions")["reasoning_effort"] == "high"

            await switch("google-gemini-4-carbon")
            assert latest("gemini-4-carbon", "/interactions")["generation_config"]["thinking_level"] == "low"
            assert "after the next successful compact" in await cli("/think high")
            assert "fixture reply" in await cli("Follow up before Gemini compaction.")
            assert latest("gemini-4-carbon", "/interactions")["generation_config"]["thinking_level"] == "low"
            assert "Zml4dHVyZQ==" in json.dumps(latest("gemini-4-carbon", "/interactions"))
            compact = await cli("/compact")
            assert "did not complete" not in compact and "failed" not in compact.lower(), compact
            assert "fixture reply" in await cli("Follow up after Gemini compaction.")
            assert latest("gemini-4-carbon", "/interactions")["generation_config"]["thinking_level"] == "high"
            completed = True
        finally:
            if session is not None:
                await session.aclose()
            if not task.done():
                if completed:
                    # The private runtime uses the actual installed process
                    # shutdown handler. Do not cancel the Python scheduler in
                    # the middle of its final source dispatch.
                    os.kill(os.getpid(), signal.SIGTERM)
                else:
                    task.cancel()
            try:
                await asyncio.wait_for(asyncio.shield(task), 45 * timeout_scale)
            except asyncio.CancelledError:
                pass
        assert app.last_checkpoint_status == "l1_saved", app.last_checkpoint_error
        if native_core:
            assert handle.core._closed

    try:
        asyncio.run(run())
    finally:
        fixture.close()
