"""Real native host, local HTTP provider, no provider SDK or live endpoint."""
from __future__ import annotations

import asyncio
from pathlib import Path
import os
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading

import pytest

from tests.legacy_host.service import compose_runtime
from pal.llm import LLMEndpointRepository, RuntimeSettingRepository
from tests.legacy_runtime_app import PalRuntimeApp
from pal.shared import EndpointConfig, EventKind
from pal.wizard import WizardService
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_runtime_stability import _MemoryEndpoint


def _inline_payload(envelope):
    if isinstance(envelope, tuple) and len(envelope) == 8:
        suffix, _, _, temperature, tool_choice, model, scope, instructions = envelope
        return {"messages": json.loads(suffix) if suffix else [], "tools": [],
                "policy": {"temperature": temperature, "tool_choice": tool_choice},
                "model_hint": model, "logical_scope_id": scope, "request_instructions": instructions}
    return json.loads(envelope[0] if isinstance(envelope, tuple) else envelope)


@pytest.mark.parametrize("history_mode,execution_pilot,gate_pilot,registry_pilot,worker_pilot,result_pilot,output_pilot,catalog_pilot,rank_pilot,logical_pilot,snapshot_pilot", [
    ("legacy", False, False, False, False, False, False, False, False, False, False), ("cut", False, False, False, False, False, False, False, False, False, False),
    ("payload", False, False, False, False, False, False, False, False, False, False),
    ("legacy", True, False, False, False, False, False, False, False, False, False), ("payload", True, False, False, False, False, False, False, False, False, False),
    ("legacy", True, True, False, False, False, False, False, False, False, False), ("payload", True, True, False, False, False, False, False, False, False, False),
    ("legacy", True, True, True, False, False, False, False, False, False, False), ("payload", True, True, True, False, False, False, False, False, False, False),
    ("legacy", True, True, True, True, False, False, False, False, False, False), ("payload", True, True, True, True, False, False, False, False, False, False),
    ("legacy", True, True, True, True, True, False, False, False, False, False), ("payload", True, True, True, True, True, False, False, False, False, False),
    ("legacy", True, True, True, True, True, True, False, False, False, False), ("payload", True, True, True, True, True, True, False, False, False, False),
    ("legacy", True, True, True, True, True, True, True, False, False, False), ("payload", True, True, True, True, True, True, True, False, False, False),
    ("legacy", True, True, True, True, True, True, True, True, False, False), ("payload", True, True, True, True, True, True, True, True, False, False),
    ("legacy", True, True, True, True, True, True, True, True, True, False), ("payload", True, True, True, True, True, True, True, True, True, False),
    ("legacy", True, True, True, True, True, True, True, True, True, True), ("payload", True, True, True, True, True, True, True, True, True, True),
])
def test_native_http_through_runtime(native_module, tmp_path, monkeypatch, history_mode, execution_pilot, gate_pilot, registry_pilot, worker_pilot, result_pilot, output_pilot, catalog_pilot, rank_pilot, logical_pilot, snapshot_pilot, native_streaming=False, capture_wire=None, native_second_turn=False, default_profile=False, default_provider="test", native_tool_round=False, native_tool_context=False, native_tool_text="", native_stagnation=False):
    history_cut = history_mode != "legacy"
    history_payload = history_mode == "payload"
    if not getattr(native_module, "HTTP_ENABLED", False):
        pytest.skip("HTTP-enabled native extension required")
    if history_cut and not getattr(native_module, "HISTORY_CUT_ENABLED", False):
        pytest.skip("history cut-enabled native extension required")
    if history_payload and not getattr(native_module, "HISTORY_PAYLOAD_ENABLED", False):
        pytest.skip("history payload-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_HISTORY_CUT_PILOT", "1" if history_mode == "cut" else "0")
    monkeypatch.setenv("PAL_NATIVE_HISTORY_PAYLOAD_PILOT", "1" if history_payload else "0")
    if execution_pilot and not getattr(native_module, "EXECUTION_ROUTES_ENABLED", False):
        pytest.skip("dispatch-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_PILOT", "1" if execution_pilot and not gate_pilot else "0")
    if gate_pilot and not getattr(native_module, "EXECUTION_GATE_ENABLED", False):
        pytest.skip("gate-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_GATE_PILOT", "1" if gate_pilot and not registry_pilot else "0")
    if registry_pilot and not getattr(native_module, "EXECUTION_REGISTRY_ENABLED", False):
        pytest.skip("registry-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_REGISTRY_PILOT", "1" if registry_pilot and not worker_pilot else "0")
    if worker_pilot and not getattr(native_module, "EXECUTION_WORKER_ENABLED", False):
        pytest.skip("worker-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_WORKER_PILOT", "1" if worker_pilot and not result_pilot else "0")
    if result_pilot and not getattr(native_module, "EXECUTION_RESULT_ENABLED", False):
        pytest.skip("result-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_RESULT_PILOT", "1" if result_pilot and not output_pilot else "0")
    if output_pilot and not getattr(native_module, "EXECUTION_OUTPUT_ENABLED", False):
        pytest.skip("output-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_OUTPUT_PILOT", "1" if output_pilot and not catalog_pilot else "0")
    if catalog_pilot and not getattr(native_module, "EXECUTION_CATALOG_ENABLED", False):
        pytest.skip("catalog-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_CATALOG_PILOT", "1" if catalog_pilot and not rank_pilot else "0")
    if rank_pilot and not getattr(native_module, "EXECUTION_RANK_ENABLED", False):
        pytest.skip("rank-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_RANK_PILOT", "1" if rank_pilot and not logical_pilot else "0")
    if logical_pilot and not getattr(native_module, "EXECUTION_LOGICAL_ENABLED", False):
        pytest.skip("logical-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_LOGICAL_PILOT", "1" if logical_pilot else "0")
    if snapshot_pilot and not getattr(native_module, "EXECUTION_SNAPSHOT_ENABLED", False):
        pytest.skip("snapshot-enabled native extension required")
    monkeypatch.setenv("PAL_NATIVE_EXECUTION_SNAPSHOT_PILOT", "1" if snapshot_pilot else "0")
    if snapshot_pilot and not getattr(native_module, "PERSISTENCE_V2_ENABLED", False):
        pytest.skip("mapped native persistence required for combined native candidate")
    monkeypatch.setenv("PAL_NATIVE_PERSISTENCE_PILOT", "1" if snapshot_pilot else "0")
    requests = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            assert self.path == "/v1/chat/completions"
            assert self.headers.get("Authorization") == "Bearer local-test-only"
            requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            if capture_wire is not None:
                capture_wire.append(requests[-1])
            result = {
                "id": "local-reply", "object": "chat.completion", "created": 1, "model": "local",
                "choices": [{"index": 0, "message": {"role": "assistant", "content": "native curl response"},
                             "finish_reason": "stop"}],
                "usage": {"prompt_tokens": 10, "completion_tokens": 3, "total_tokens": 13},
            }
            first_tool = native_tool_round and len(requests) == 1
            if native_streaming:
                frames = [
                    {"id": "local-reply", "model": "local", "choices": [
                        {"index": 0, "delta": {"role": "assistant", "content": "native curl "}, "finish_reason": None}]},
                    {"id": "local-reply", "model": "local", "choices": [
                        {"index": 0, "delta": {"content": "response"}, "finish_reason": None}]},
                    {"id": "local-reply", "model": "local", "choices": [
                        {"index": 0, "delta": {}, "finish_reason": "stop"}]},
                    {"id": "local-reply", "model": "local", "choices": [], "usage": result["usage"]},
                ]
                if first_tool:
                    frames = [
                        {"id": "local-tool", "model": "local", "choices": [
                            {"index": 0, "delta": {"role": "assistant", "tool_calls": [{
                                "index": 0, "id": "native-call", "type": "function",
                                "function": {"name": "call_tool", "arguments": json.dumps(
                                    {"name": "native_worker_probe", "args": {}})}}]}, "finish_reason": None}]},
                        {"id": "local-tool", "model": "local", "choices": [
                            {"index": 0, "delta": {}, "finish_reason": "tool_calls"}]},
                        {"id": "local-tool", "model": "local", "choices": [], "usage": result["usage"]},
                    ]
                    if native_tool_text:
                        frames[0]["choices"][0]["delta"]["content"] = native_tool_text
                data = ("".join("data: " + json.dumps(frame) + "\n\n" for frame in frames)
                        + "data: [DONE]\n\n").encode()
            else:
                data = json.dumps(result).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if native_streaming else "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    monkeypatch.setenv("PAL_NATIVE_HTTP_PILOT", "1")
    if default_profile:
        from tests.legacy_host.native_profile import _PILOTS
        for variable in _PILOTS.values():
            monkeypatch.delenv(variable, raising=False)
    monkeypatch.setenv("PAL_TEST_LOCAL_NATIVE_KEY", "local-test-only")
    monkeypatch.setenv("NO_PROXY", "localhost,127.0.0.1")
    monkeypatch.setenv("no_proxy", "localhost,127.0.0.1")

    async def run():
        wizard = WizardService()
        provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
        if native_stagnation:
            (tmp_path / "runtime" / "config.toml").write_text("[stagnation]\nrepeat_threshold = 1\n")
        repo = LLMEndpointRepository()
        repo.upsert(endpoint_id=f"{default_provider}-local", provider=default_provider, model_id="local",
                    display_name="Loopback", wire_shape="openai_completion",
                    base_url=f"http://127.0.0.1:{server.server_port}/v1",
                    auth_kind="api_key_ref", credential_ref="PAL_TEST_LOCAL_NATIVE_KEY",
                    context_window=200000, max_output_tokens=8192,
                    thinking_levels_blob=["off"], default_thinking_level="off",
                    supports_tools=True, supports_streaming=native_streaming, supports_vision=False,
                    input_modalities_blob=["text"], output_modalities_blob=["text"],
                    priority=0, enabled=True, capabilities_blob={})
        RuntimeSettingRepository().set_active_llm_endpoint_id(f"{default_provider}-local")
        startup = None
        if not default_profile:
            from tests.legacy_host.native_startup import NativeStartupSelection
            from tests.legacy_host.native_profile import select_native_profile
            root = provisioned.registration.runtime.runtime_root
            profile = select_native_profile(native_module, root, os.environ)
            assert profile.mode == "pilot"
            startup = NativeStartupSelection.bind(root, native_module, profile)
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True, _native_startup=startup)
        if default_profile:
            assert handle.native_profile.mode == "default" and handle.native_profile.persistence
        from pal.memory.history_owner import NativeHistoryOwner
        assert handle.memory_service.l2_store is None
        assert isinstance(handle.memory_service.history_root._owner, NativeHistoryOwner) is history_cut
        from pal.memory.native_turn_storage import NativeTurnTable
        assert isinstance(handle.memory_service.l1_store.turns._records, NativeTurnTable) is history_payload
        from pal.execution.native_dispatch import NativeDispatch
        assert isinstance(handle.core.context.execution_runtime.registry_generation.dispatch, NativeDispatch) is execution_pilot
        from pal.foundation.native_lifecycle_gate import NativeLifecycleGate, NativeGateError, GateCode
        lifecycle_gate = handle.core.context.execution_runtime.lifecycle_gate
        assert isinstance(lifecycle_gate, NativeLifecycleGate) is gate_pilot
        execution = handle.core.context.execution_runtime
        from pal.execution.native_logical_state import NativeLogicalState
        assert isinstance(execution.logical_state, NativeLogicalState) is logical_pilot
        from pal.execution.native_result_snapshots import NativeResultSnapshotStore
        assert isinstance(execution.result_snapshots, NativeResultSnapshotStore) is snapshot_pilot
        if snapshot_pilot:
            ref = execution.result_snapshots.capture("native runtime evidence", call_id="receipt", lifetime="probe")
            assert execution.result_snapshots.lookup_path(ref.path) == ref
            execution.result_snapshots.finish_delivery(lifetime="probe", call_id="receipt")
            assert not Path(ref.path).exists()
        from pal.execution.native_catalog import NativeDiscoveryCatalog
        assert isinstance(execution.registry_generation.catalog, NativeDiscoveryCatalog) is catalog_pilot
        if catalog_pilot:
            assert execution.registry_generation.catalog is not None
            assert (execution.registry_generation.catalog.ranker is not None) is rank_pilot
            assert execution.registry_generation.provider_contracts()
        assert (execution.native_registry_owner is not None) is registry_pilot
        from pal.execution.native_result_rules import NativeResultRules
        assert isinstance(execution.registry_generation.result_rules, NativeResultRules) is result_pilot
        from pal.execution.native_output_rules import NativeOutputRules
        assert isinstance(execution.registry_generation.result_rules.output_rules, NativeOutputRules) is output_pilot
        if registry_pilot:
            assert lifecycle_gate.registry_revision() == execution.registry_generation.generation_id
            assert lifecycle_gate.worker_enabled is worker_pilot
        endpoint = _MemoryEndpoint(endpoint=EndpointConfig(endpoint_id="memory_native_http",
                                   channel_kind="memory", binding_key="memory://native-http"))
        handle.channel_runtime.register_endpoint(endpoint)
        app = PalRuntimeApp(handle)
        if snapshot_pilot:
            from pal.memory.persistence.native_journal import NativeMappedJournalStore

            def forbidden_blocking_journal(*args, **kwargs):
                raise AssertionError("native resident called the blocking journal facade")

            for method in ("read", "save", "save_history", "reset"):
                monkeypatch.setattr(NativeMappedJournalStore, method, forbidden_blocking_journal)
        if snapshot_pilot and history_payload:
            from pal.memory.runtime_state import MemoryRuntimeStatePort
            legacy_capture = MemoryRuntimeStatePort.snapshot_state

            def forbid_native_full_capture(port):
                if port.service is handle.memory_service:
                    raise AssertionError("native resident checkpoint reserialized its Python L1 view")
                return legacy_capture(port)

            monkeypatch.setattr(MemoryRuntimeStatePort, "snapshot_state", forbid_native_full_capture)
        from pal.memory.persistence.native_journal import NativeMappedJournalStore
        assert isinstance(app.history.store, NativeMappedJournalStore) is snapshot_pilot
        task = asyncio.create_task(app.run())
        try:
            async with asyncio.timeout(30):
                while not handle.core.bridge.snapshot()["serving"] or not handle.core._started:
                    if task.done():
                        task.result()
                    await asyncio.sleep(.01)
                if worker_pilot:
                    from pal.execution.tool_facade import CompleteResult, EmptyToolInput, EmptyToolOutput, ToolHandlerResult
                    from pal.execution.contracts import CapabilityResult, ToolCallBudget
                    from pal.execution.tool_semantics import INDIRECT_NONE
                    from pal.shared.tool_protocol import ToolContextMessageIR, new_tool_call
                    from tests.capability_fixture import mount_test_capability
                    main_thread = threading.get_ident()
                    executed = []
                    def callback(_):
                        executed.append(threading.get_ident())
                        if output_pilot:
                            text = "native tool body " + "x" * 100000 if native_tool_round else "你🙂" * 1000
                            context = (ToolContextMessageIR("native authored context 继续", "reference",
                                {"source_tool_call_id": "spoofed", "source_tool_name": "spoofed", "nested": {"value": [1, "你"]},
                                 "background_workflow_id": "native-context-fixture"}),) if native_tool_context else ()
                            if context:
                                from pal.shared import RuntimeStatus
                                return CapabilityResult(status=RuntimeStatus.OK, text=text, llm_text=text, structured={}, context_messages=context)
                            return ToolHandlerResult(output={}, llm_text=text)
                        return {}
                    probe = mount_test_capability(execution, alias="native_worker_probe",
                        canonical_path="op_test_native_worker_probe", InputModel=EmptyToolInput,
                        OutputModel=EmptyToolOutput, execution=INDIRECT_NONE(is_parallel_safe=False), handler=callback)
                    assert isinstance(execution.registry_generation.record_for_alias("native_worker_probe").result_rules, NativeResultRules) is result_pilot
                    if output_pilot:
                        canonical = await execution.execute_tool_async(new_tool_call(name="call_tool", args={"name": "native_worker_probe", "args": {}}),
                            budget=ToolCallBudget(max_output_chars=800, preview_chars=300))
                        assert canonical.ok and canonical.snapshot_refs
                        result = canonical.invocation_result
                    else:
                        result = await execution.invoke_indirect_tool_async(new_tool_call(name="native_worker_probe", args={}))
                    assert isinstance(result, CompleteResult)
                    assert len(executed) == 1 and executed[0] != main_thread
                    if not native_tool_round:
                        execution.unmount_subtree(probe)
                endpoint.accept_raw({"text": "offline native HTTP test"}, event_kind=EventKind.USER_MESSAGE,
                                    reply_target={"session_id": "native-http"})
                while not endpoint.sent_replies:
                    if task.done():
                        task.result()
                    await asyncio.sleep(.01)
                while handle.core.bridge.snapshot()["phase"] != "idle":
                    await asyncio.sleep(.01)
                if native_second_turn:
                    before = len(endpoint.sent_replies)
                    endpoint.accept_raw({"text": "second offline native HTTP test"}, event_kind=EventKind.USER_MESSAGE,
                                        reply_target={"session_id": "native-http"})
                    while len(endpoint.sent_replies) <= before:
                        if task.done():
                            task.result()
                        await asyncio.sleep(.01)
                    while handle.core.bridge.snapshot()["phase"] != "idle":
                        await asyncio.sleep(.01)
            assert any("native curl response" in text for text in endpoint.sent_replies), endpoint.sent_replies
            assert len(requests) == (2 if native_second_turn else 1) + int(native_tool_round) and requests[0]["model"] == "local"
            if native_tool_round:
                assert len(executed) == 2 and all(ident != main_thread for ident in executed)
                execution.unmount_subtree(probe)
            if native_streaming:
                assert requests[0]["stream"] is True and requests[0]["stream_options"] == {"include_usage": True}
        finally:
            if not task.done():
                task.cancel()
            try:
                await task
            except asyncio.CancelledError:
                pass
        assert app.last_checkpoint_status == "l1_saved"
        if snapshot_pilot:
            from pal.memory.persistence.journal import ResidentJournalStore
            recovered = ResidentJournalStore(tmp_path / "runtime", read_only=True).read()
            assert recovered and recovered["sequence"] == app.history.store.sequence
            assert recovered["modules"]["memory"]["payload"]["l1_turns"]
            # Current Python resident can restore and durably rebase the
            # exact native file format without invoking the native extension.
            from tests.legacy_runtime_app import build_runtime_app
            from pal.memory.persistence.mapped_journal import MappedJournalStore
            rollback = build_runtime_app(tmp_path / "runtime", native_core=False)
            try:
                assert isinstance(rollback.history.store, MappedJournalStore)
                await rollback._restore_checkpoint_async()
                assert rollback.last_checkpoint_status == "restored", rollback.last_checkpoint_error
                assert rollback.history.store.sequence > recovered["sequence"]
                assert rollback.handle.memory_service.l2_store is not None
                assert rollback.handle.memory_service.history_root.all_turns()
                if default_profile:
                    # Restore/rebase alone never exercises newly authored
                    # Python semantic values. A rollback must remain writable.
                    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
                    from pal.memory.contracts import L1MessageKind
                    memory = rollback.handle.memory_service
                    memory.begin_l1_turn("portable-new-turn", user_text="portable successor")
                    message = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("portable reply"),),
                                            semantic_kind=L1MessageKind.ASSISTANT_REPLY)
                    assert type(message.semantic_kind) is str
                    memory.stream_l1_assistant("portable-new-turn", message)
                    memory.settle_l1_turn("portable-new-turn")
                    assert await rollback.history.checkpoint_async("portable_successor"), rollback.history.last_error
                    point = rollback.history.store.read()
                    assert point["modules"]["memory"]["payload"]["l1_turns"][-1]["turn_id"] == "portable-new-turn"
            finally:
                await rollback.handle.stop_async()
                rollback.history.store.close()

        assert bool(handle.memory_service.history_root.all_turns())
        if gate_pilot:
            with pytest.raises(NativeGateError) as closed:
                lifecycle_gate.snapshot()
            assert closed.value.code is GateCode.CLOSED

    try:
        asyncio.run(run())
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("provider,expected_native", [("test", True), ("openai", True), ("deepseek", False)])
def test_default_native_composition_with_real_http_and_portable_restore(native_module, tmp_path, monkeypatch, provider, expected_native):
    # An earlier image missing required model access cannot be admitted
    # as the default Native composition. The old portable differential
    # branch belongs to an explicitly selected pilot, not a default
    # resident silently switching implementation.
    if not expected_native:
        from tests.legacy_host.native_startup import NativeStartupSelection
        from tests.legacy_host.native_profile import _PILOTS
        for variable in _PILOTS.values():
            monkeypatch.delenv(variable, raising=False)
        monkeypatch.setattr(native_module, "MODEL_API_KEY_ACCESS_ENABLED", 0)
        root = tmp_path / "unadmitted"
        with pytest.raises(RuntimeError, match="requires the complete model service declaration"):
            NativeStartupSelection.select(root)
        assert not root.exists()
        return
    if provider == "openai" and not getattr(native_module, "MODEL_AUTOMATIC_CACHE_ENABLED", False):
        pytest.skip("automatic cache image required")
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.shapes.openai_completion import OpenAICompletionCodec
    from pal.llm.ir import NativeProjectedMessages, NativeRightMessages, NativePreviewParts, NativePresentationUpdate
    from pal.memory.native_selection import NativeActiveTurn, NativeSelectedTurn
    from pal.memory.native_turn_storage import NativeTurnTable
    from pal.memory.turn_ir import L1TurnState
    from tests.legacy_host.turn_executor import TurnExecutor
    from pal.memory.history_root import HistoryRoot
    from pal.memory.native_submission import NativeSubmissionMessages
    from pal.memory import prompt_context
    from pal.memory.service import MemoryService
    from pal.memory.contracts import L1CloseKind
    selected_requests, selected_reads, settled_reads = [], [], []
    native_closures, native_replies = [], []
    native_context_plans, portable_context_plans = [], []
    native_prompt_surfaces = []
    native_l1_surfaces = []
    from pal.core.native_prompt_layout import NativePromptLayout
    old_l1_surface = NativePromptLayout.compile_l1_surface

    def compile_l1_surface(layout, fragments, overlays, **kwargs):
        result = old_l1_surface(layout, fragments, overlays, **kwargs)
        native_l1_surfaces.append((kwargs.get("project") is not None, result))
        return result

    monkeypatch.setattr(NativePromptLayout, "compile_l1_surface", compile_l1_surface)
    from tests.legacy_host.prompt_compiler import PromptCompiler
    original_compile_messages = PromptCompiler._compile_prompt_ir_messages
    def compile_messages(compiler, prompt_ir, **kwargs):
        if kwargs.get("include_context") is False:
            native_prompt_surfaces.append(prompt_ir.turn_kind)
        return original_compile_messages(compiler, prompt_ir, **kwargs)
    monkeypatch.setattr(PromptCompiler, "_compile_prompt_ir_messages", compile_messages)
    active_reads, active_materializations, active_records = [], [], []
    right_reads, right_budgets, right_sends = [], [], []
    submitted, submission_reads, accepted_proofs = [], [], []
    from pal.llm.ir import NativeReplayPayload, NativeTerminalParts
    native_replays, replay_reads, native_parts, part_reads = [], [], [], []
    old_replay_read = NativeReplayPayload._materialize
    def read_replay(payload):
        import traceback
        replay_reads.append("".join(traceback.format_stack(limit=12)))
        return old_replay_read(payload)
    monkeypatch.setattr(NativeReplayPayload, "_materialize", read_replay)
    old_part_read = NativeTerminalParts._materialize
    def read_parts(parts):
        import traceback
        part_reads.append("".join(traceback.format_stack(limit=12)))
        return old_part_read(parts)
    monkeypatch.setattr(NativeTerminalParts, "_materialize", read_parts)
    native_writes, legacy_writes, budget_writes, preview_reads, preview_updates = [], [], [], [], []
    old_native_write = NativeTurnTable.stream_native_response
    old_legacy_write = NativeTurnTable.stream_assistant
    old_remember = NativeModelHost.remember_budget
    old_finish_catalogue = NativeModelHost.finish_catalogue_generation
    catalogue_settlements = []
    generation_terminal_owners = []
    old_preview_read = NativePreviewParts._materialize
    old_preview_update = TurnExecutor._preview_ir_stream_update
    from pal.llm.native_model_service import NativeComplete
    presentation_tasks = []
    old_presentation_poll = NativeModelHost.take_presentation_poll

    def presentation_poll(host, stream, ticket, response_id):
        value, error = old_presentation_poll(host, stream, ticket, response_id)
        if isinstance(value, (NativePresentationUpdate, NativeComplete)):
            presentation_tasks.append((response_id, value, asyncio.current_task()))
        return value, error

    monkeypatch.setattr(NativeModelHost, "take_presentation_poll", presentation_poll)

    def write_native(table, turn_id, message, provisional, timestamp, **kwargs):
        accepted = old_native_write(table, turn_id, message, provisional, timestamp, **kwargs)
        native_writes.append((accepted, message.native_response_pin, provisional))
        if message.has_certified_native_replay:
            native_replays.append(message.replay.payload)
            assert type(message.parts) is NativeTerminalParts
            native_parts.append(message.parts)
        return accepted

    def write_legacy(table, turn_id, message, **kwargs):
        legacy_writes.append(message.message_id)
        return old_legacy_write(table, turn_id, message, **kwargs)

    def remember(host, endpoint, scope, boundary, request, response, *args, **kwargs):
        budget_writes.append(response.native_response_pin)
        return old_remember(host, endpoint, scope, boundary, request, response, *args, **kwargs)

    def finish_catalogue(host, first, intent, **kwargs):
        receipt = old_finish_catalogue(host, first, intent, **kwargs)
        catalogue_settlements.append((first.message.native_response_pin, receipt))
        return receipt

    def read_preview(parts):
        preview_reads.append(parts.receipt.sequence)
        return old_preview_read(parts)

    async def preview_update(executor, continuation, update):
        if getattr(native_module, "CHANNEL_PREVIEW_ENABLED", False):
            assert isinstance(continuation.channel_preview, native_module.ChannelPreview)
        if isinstance(update, NativePresentationUpdate) or isinstance(update.response.message.parts, NativePreviewParts):
            preview_updates.append(update)
        return await old_preview_update(executor, continuation, update)

    monkeypatch.setattr(NativeTurnTable, "stream_native_response", write_native)
    monkeypatch.setattr(NativeTurnTable, "stream_assistant", write_legacy)
    monkeypatch.setattr(NativeModelHost, "remember_budget", remember)
    monkeypatch.setattr(NativeModelHost, "finish_catalogue_generation", finish_catalogue)
    monkeypatch.setattr(NativePreviewParts, "_materialize", read_preview)
    monkeypatch.setattr(TurnExecutor, "_preview_ir_stream_update", preview_update)
    old_prepare = HistoryRoot.prepare_submission
    old_commit = HistoryRoot.commit_submission
    old_measure = NativeModelHost.measure_budget
    old_read = NativeSelectedTurn.materialize
    old_active_read = NativeActiveTurn.materialize
    old_active_record = NativeTurnTable.active_record
    old_build = TurnExecutor.build_turn_prompt
    old_get = NativeTurnTable.get
    assembling = 0
    submitting = 0
    old_context_plan = NativeTurnTable.prepare_prompt_plan
    old_portable_context_plan = prompt_context.prepare_context
    old_close_record = MemoryService.publish_native_l1_close
    old_record_reply = MemoryService.record_conversation_reply
    old_record_action = NativeTurnTable.prepare_record_action

    def forbidden_history(*args, **kwargs):
        raise AssertionError("native record effect used Python history payload")

    def close_record(service, turn_id, kind, **kwargs):
        if not getattr(native_module, "HISTORY_RECORD_ACTION_ENABLED", False):
            return old_close_record(service, turn_id, kind, **kwargs)
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden_history)
            patch.setattr(NativeTurnTable, "prepare", forbidden_history)
            receipt = old_close_record(service, turn_id, kind, **kwargs)
        if receipt:
            native_closures.append((turn_id, kind))
        return receipt

    def record_reply(service, *args, **kwargs):
        if not getattr(native_module, "HISTORY_RECORD_ACTION_ENABLED", False):
            return old_record_reply(service, *args, **kwargs)
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden_history)
            patch.setattr(NativeTurnTable, "prepare", forbidden_history)
            return old_record_reply(service, *args, **kwargs)

    def record_action(table, turn_id, action, **kwargs):
        from pal.memory.turn_storage import ConversationReply
        receipt = old_record_action(table, turn_id, action, **kwargs)
        if receipt is not None and isinstance(action, ConversationReply):
            native_replies.append((turn_id, action.text))
        return receipt

    monkeypatch.setattr(MemoryService, "publish_native_l1_close", close_record)
    monkeypatch.setattr(MemoryService, "record_conversation_reply", record_reply)
    monkeypatch.setattr(NativeTurnTable, "prepare_record_action", record_action)

    def native_context_plan(table, turn_id, request, **kwargs):
        receipt = old_context_plan(table, turn_id, request, **kwargs)
        if assembling and receipt is not None:
            native_context_plans.append(turn_id)
        return receipt

    def portable_context_plan(*args, **kwargs):
        if assembling:
            portable_context_plans.append(True)
        return old_portable_context_plan(*args, **kwargs)

    monkeypatch.setattr(NativeTurnTable, "prepare_prompt_plan", native_context_plan)
    monkeypatch.setattr(prompt_context, "prepare_context", portable_context_plan)

    def prepare(root, ids):
        nonlocal submitting
        submitting += 1
        try:
            proof = old_prepare(root, ids)
            if isinstance(proof.messages, NativeSubmissionMessages):
                submitted.append(proof.messages)
            return proof
        finally:
            submitting -= 1

    def commit(root, proof, ids):
        nonlocal submitting
        submitting += 1
        try:
            accepted = old_commit(root, proof, ids)
            if isinstance(proof.messages, NativeSubmissionMessages) and proof.messages:
                accepted_proofs.append(accepted)
            return accepted
        finally:
            submitting -= 1

    def build(executor, *args, **kwargs):
        nonlocal assembling
        assembling += 1
        try:
            if getattr(native_module, "EXECUTION_CATALOG_PRESENTATION_ENABLED", False):
                from pal.execution.native_catalog import NativeDiscoveryCatalog
                from pal.execution import tool_registry
                def forbidden(*a, **k):
                    pytest.fail("native prompt reconstructed catalog domain JSON or portable alias index")
                with monkeypatch.context() as patch:
                    patch.setattr(NativeDiscoveryCatalog, "domain_catalog", forbidden)
                    patch.setattr(tool_registry, "_unambiguous_alias_translations", forbidden)
                    return old_build(executor, *args, **kwargs)
            return old_build(executor, *args, **kwargs)
        finally:
            assembling -= 1

    def get(table, turn_id):
        value = old_get(table, turn_id)
        if submitting:
            import traceback
            submission_reads.append("".join(traceback.format_stack(limit=20)))
        if assembling and value is not None:
            import traceback
            trace = "".join(traceback.format_stack(limit=20))
            if value.state != L1TurnState.ACTIVE:
                settled_reads.append((turn_id, trace))
            else:
                active_reads.append((turn_id, trace))
        return value

    def record_active(table, turn_id):
        receipt = old_active_record(table, turn_id)
        if assembling and receipt is not None and receipt.value is not None:
            active_records.append(receipt.value)
        return receipt

    def materialize_active(record):
        import traceback
        active_materializations.append((record.turn_id, "".join(traceback.format_stack(limit=20))))
        return old_active_read(record)

    def measure(host, endpoint, scope, boundary, request, **kwargs):
        if isinstance(request.messages, NativeProjectedMessages) and request.native_history_projection.batches:
            selected_requests.append(request.messages)
        return old_measure(host, endpoint, scope, boundary, request, **kwargs)

    def materialize(record):
        import traceback
        selected_reads.append((record.turn_id, "".join(traceback.format_stack(limit=20))))
        return old_read(record)

    preamble_sends = []
    old_sync = NativeModelHost.synchronize_left
    def observe_preamble(host, endpoint, scope, preamble, batches, **kwargs):
        preamble_sends.append(preamble)
        return old_sync(host, endpoint, scope, preamble, batches, **kwargs)
    monkeypatch.setattr(NativeModelHost, "synchronize_left", observe_preamble)
    old_right = NativeRightMessages._materialize
    old_budget_value = NativeModelHost._budget_value
    old_request_value = NativeModelHost._request
    old_catalogue_prepare = NativeModelHost.prepare_catalogue_request
    old_catalogue_receipt = NativeModelHost.catalogue_budget_receipt
    catalogue_preparations, catalogue_budget_receipts, deferred_budget_values = [], [], []

    def read_right(view):
        import traceback
        right_reads.append("".join(traceback.format_stack(limit=20)))
        return old_right(view)

    def budget_value(host, endpoint, scope, boundary, request, *args, **kwargs):
        value = old_budget_value(host, endpoint, scope, boundary, request, *args, **kwargs)
        right_budgets.append((request, value))
        if kwargs.get("defer_policy"):
            deferred_budget_values.append((request, value))

        return value

    def catalogue_prepare(host, endpoint, digest, generation, scope, boundary, request, *args, **kwargs):
        if isinstance(request.messages, NativeProjectedMessages) and request.native_history_projection.batches:
            selected_requests.append(request.messages)
        decision, guard, raw = old_catalogue_prepare(host, endpoint, digest, generation, scope, boundary, request, *args, **kwargs)
        catalogue_preparations.append((request, decision, guard, raw))
        return decision, guard, raw

    def catalogue_receipt(host, endpoint, scope, boundary, request, value, **kwargs):
        receipt = old_catalogue_receipt(host, endpoint, scope, boundary, request, value, **kwargs)
        catalogue_budget_receipts.append((request, value, receipt))
        return receipt

    def request_value(host, endpoint, request, timeout_ms):
        value = old_request_value(host, endpoint, request, timeout_ms)
        right_sends.append((request, value))
        return value

    monkeypatch.setattr(NativeRightMessages, "_materialize", read_right)
    monkeypatch.setattr(NativeModelHost, "_budget_value", budget_value)
    monkeypatch.setattr(NativeModelHost, "prepare_catalogue_request", catalogue_prepare)
    monkeypatch.setattr(NativeModelHost, "catalogue_budget_receipt", catalogue_receipt)
    monkeypatch.setattr(NativeModelHost, "_request", request_value)
    monkeypatch.setattr(NativeModelHost, "measure_budget", measure)
    monkeypatch.setattr(NativeSelectedTurn, "materialize", materialize)
    monkeypatch.setattr(NativeActiveTurn, "materialize", materialize_active)
    monkeypatch.setattr(NativeTurnTable, "active_record", record_active)
    monkeypatch.setattr(TurnExecutor, "build_turn_prompt", build)
    monkeypatch.setattr(NativeTurnTable, "get", get)
    monkeypatch.setattr(HistoryRoot, "prepare_submission", prepare)
    monkeypatch.setattr(HistoryRoot, "commit_submission", commit)
    retained_sends = []
    native_calls, python_encodes = [], []
    original_generate = NativeModelHost.generate
    original_encode = OpenAICompletionCodec.encode

    def generate(host, endpoint, request, response_id, **kwargs):
        native_calls.append((kwargs.get("poll"), kwargs.get("left")))
        generation_terminal_owners.append(host.owns_generation_terminal)
        if host.retains_generate_input:
            seed = kwargs["generation_input"]
            assert seed.source() is request and seed.endpoint == endpoint
            retained_sends.append((request, kwargs["layout"]))
        return original_generate(host, endpoint, request, response_id, **kwargs)

    def encode(codec, request, context):
        python_encodes.append(request.logical_scope_id)
        return original_encode(codec, request, context)

    monkeypatch.setattr(NativeModelHost, "generate", generate)
    monkeypatch.setattr(OpenAICompletionCodec, "encode", encode)
    delivered = []
    if getattr(native_module, "NATIVE_ACCEPTED_OUTPUT_ENABLED", False):
        from pal.foundation.native_ir_pin import NativeIRPin
        read_output = NativeIRPin.read_accepted_output
        def present(pin, size, terminal):
            result = read_output(pin, size, terminal)
            delivered.append((terminal, result))
            return result
        monkeypatch.setattr(NativeIRPin, "read_accepted_output", present)
    effort_openings = []
    generation_levels = []
    if getattr(native_module, "HISTORY_GENERATION_FACTS_ENABLED", False):
        from pal.memory import native_turn_storage
        from pal.memory.native_selection import NativeActiveMetadata
        read_level = native_turn_storage._NativeEffortReader.generation_level
        def observe_level(*args):
            level = read_level(*args)
            generation_levels.append(level)
            return level
        monkeypatch.setattr(native_turn_storage._NativeEffortReader, "generation_level", observe_level)
        monkeypatch.setattr(NativeActiveMetadata, "_materialize", lambda *_: pytest.fail("ordinary SSE requested whole active metadata"))
    if getattr(native_module, "HISTORY_EFFORT_ENABLED", False):
        publish_opening = MemoryService.try_publish_opening
        def observe_opening(service, turn, opening, *, effort=None):
            accepted = publish_opening(service, turn, opening, effort=effort)
            if accepted and effort is not None:
                effort_openings.append((turn, effort.desired))
            return accepted
        monkeypatch.setattr(MemoryService, "try_publish_opening", observe_opening)
    wire = []
    test_native_http_through_runtime(
        native_module, tmp_path, monkeypatch, "payload",
        True, True, True, True, True, True, True, True, True, True,
        native_streaming=True, native_second_turn=True, default_profile=True, default_provider=provider, capture_wire=wire,
    )
    if getattr(native_module, "HISTORY_EFFORT_ENABLED", False):
        assert len({identity for identity, _ in effort_openings}) == 2
        assert [desired for _, desired in effort_openings] == ["off", "off"]
    if getattr(native_module, "HISTORY_GENERATION_FACTS_ENABLED", False):
        assert generation_levels == ["off"] * 4
    assert len(wire) == 2
    if provider == "openai":
        assert wire[0]["prompt_cache_key"].startswith("pal-")
        assert wire[0]["prompt_cache_key"] == wire[1]["prompt_cache_key"]
    if getattr(native_module, "HISTORY_SUBMISSION_ENABLED", False):
        assert submitted and any(submitted), "ordinary transport admission must hold a native proof"
        assert sum(accepted_proofs) == 2, "both real submissions must advance their exact captured cut"
        assert not submission_reads and all(not proof.materialized for proof in submitted), "\n".join(submission_reads)
    if expected_native:
        if getattr(native_module, "NATIVE_ACCEPTED_OUTPUT_ENABLED", False):
            assert delivered == [(True, ("native curl response", "stop"))] * 2
        serialized_history = json.dumps(wire[1]["messages"])
        assert '"offline native HTTP test"' in serialized_history
        assert "native curl response" in serialized_history
        assert "second offline native HTTP test" in serialized_history
        assert len(native_calls) == 2 and all(poll and left is not None for poll, left in native_calls)
        assert not python_encodes  # no Python wire proof or second codec
        if getattr(native_module, "HISTORY_RESPONSE_PIN_ENABLED", False):
            assert len(native_writes) == 2 and all(ok and pin is not None and not provisional for ok, pin, provisional in native_writes)
            assert not legacy_writes
            if any(generation_terminal_owners):
                from pal.llm.native_model_service import BudgetCode, NativeGenerationSettled
                assert all(generation_terminal_owners)
                assert not budget_writes, "native terminal owns usage; do not publish it again through Python"
                assert [pin for pin, _ in catalogue_settlements] == [pin for _, pin, _ in native_writes]
                assert all(isinstance(receipt, NativeGenerationSettled) and receipt.accepted
                           and receipt.usage.code is BudgetCode.OK and receipt.usage.published
                           for _, receipt in catalogue_settlements)
            else:
                assert budget_writes == [pin for _, pin, _ in native_writes]
            assert len(preview_updates) == 4 and not preview_reads
            if getattr(native_module, "MODEL_PRESENTATION_POLL_ENABLED", False):
                from pal.llm.native_model_invocation import materialize_presentation
                from pal.foundation.fd_lease import _require_detached_value
                assert all(type(update) is NativePresentationUpdate for update in preview_updates)
                assert [update.preview.sequence for update in preview_updates] == [1, 2, 1, 2]
                for response_id in {update.response_id for update in preview_updates}:
                    polls = [row for row in presentation_tasks if row[0] == response_id]
                    assert len(polls) == 3 and isinstance(polls[-1][1], NativeComplete)
                    # After the first semantic receipt, further deltas and
                    # terminal are consumed on the same owning task.
                    assert polls[0][2] is not polls[1][2]
                    assert polls[1][2] is polls[2][2]
                for update in preview_updates:
                    _require_detached_value(update)
                # Compatibility projection is a cold, explicit read after
                # both native streams and the resident have joined.
                assert [materialize_presentation(update).text for update in preview_updates] == [
                    "native curl ", "native curl response"] * 2
            else:
                assert all(not update.response.message.parts.materialized for update in preview_updates)
                # The pins are detached immutable values: they remain readable and
                # usable after both model streams and their runtime have joined.
                from dataclasses import replace
                from pal.foundation.fd_lease import FdLeaseInvariantError, _require_detached_value
                from pal.foundation.native_ir_pin import NativeIRPin, NativeIRPinKind
                from pal.llm.serde import message_to_payload
                from pal.memory.native_turn_storage import native_turn_table_factory
                from pal.memory.turn_ir import L1TurnStore
                assert [update.native_delta.sequence for update in preview_updates] == [1, 2, 1, 2]
                assert [update.response.text for update in preview_updates] == ["native curl ", "native curl response"] * 2
                for offset in (0, 2):
                    direct = L1TurnStore(table_factory=native_turn_table_factory(native_module))
                    portable = L1TurnStore()
                    portable.append(direct.begin("parity", user_text="fixed"))
                    for update in preview_updates[offset:offset + 2]:
                        delta = update.native_delta
                        assert delta is not None
                        _require_detached_value(delta.pin)
                        with pytest.raises(FdLeaseInvariantError):
                            _require_detached_value(delta.pin.handle)
                        with pytest.raises(ValueError, match="invalid detached"):
                            NativeIRPin(NativeIRPinKind.RESPONSE, delta.pin.handle)
                        assert direct.stream_native_delta("parity", delta, "stamp")
                        msg = replace(update.response.message, parts=tuple(update.response.message.parts),
                                      semantic_kind="assistant_reply", metadata={
                                          **update.response.message.metadata, "conversation_timestamp": "stamp"})
                        portable.stream_assistant("parity", msg)
                        one, two = direct.get("parity"), portable.get("parity")
                        assert one.revision == two.revision
                        assert [message_to_payload(m) for m in one.messages] == [message_to_payload(m) for m in two.messages]
                        altered = replace(update, response=replace(update.response, message=msg))
                        assert altered.native_delta is None
        if getattr(native_module, "HISTORY_ACTIVE_PROJECTION_ENABLED", False):
            pinned_tools = getattr(native_module, "FROZEN_MODEL_TOOLS_ENABLED", False)
            assert right_budgets and all(len(value) == (9 if pinned_tools else 8) for _, value in right_budgets)
            if getattr(native_module, "MODEL_BOUNDARY_PROFILE_ENABLED", False):
                profiles = [value[2] for _, value in right_budgets if value[1]]
                assert profiles and all(type(profile) is tuple and len(profile) == 2 and
                                        type(profile[0]) is int and len(profile[1]) == 64 for profile in profiles)
            if pinned_tools:
                frozen = right_budgets[0][0].native_tools
                assert frozen is not None and frozen.definitions
                assert all(request.native_tools is frozen and value[8] is frozen.handle and _inline_payload(value[5])["tools"] == []
                           for request, value in right_budgets)
            if hasattr(native_module, "compile_retained_request_policy"):
                retained = [(request, value[5]) for request, value in right_budgets if request.policy.native_policy_pin is not None]
                if catalogue_preparations:
                    from pal.llm.native_model_service import RequestPolicyCode
                    assert deferred_budget_values and catalogue_budget_receipts
                    assert not retained, "the native catalogue owns policy compilation and the retained generation input"
                    for request, value in deferred_budget_values:
                        envelope = value[5]
                        assert isinstance(envelope, tuple) and len(envelope) == 8
                        assert envelope[2] is None
                        assert envelope[3:] == (request.policy.temperature, request.policy.tool_choice,
                                               request.model_hint, request.logical_scope_id, request.request_instructions)
                    for authored, decision, guard, raw in catalogue_preparations:
                        assert decision[0] == RequestPolicyCode.OK and guard is not None and raw is not None
                        assert any(prepared.messages is authored.messages and prepared_raw is raw
                                   for prepared, prepared_raw, _ in catalogue_budget_receipts)
                else:
                    assert retained
                for request, envelope in retained:
                    assert isinstance(envelope, tuple)
                    if getattr(native_module, "MODEL_BUDGET_SURFACE_ENABLED", False) and pinned_tools:
                        assert len(envelope) == 8
                        assert envelope[3:] == (request.policy.temperature, request.policy.tool_choice,
                                               request.model_hint, request.logical_scope_id, request.request_instructions)
                        assert isinstance(request.messages, (NativeRightMessages, NativeProjectedMessages))
                        right = request.messages.right if isinstance(request.messages, NativeProjectedMessages) else request.messages
                        assert isinstance(right, NativeRightMessages)
                        if not right.tail:
                            assert envelope[0] == ""
                    else:
                        assert len(envelope) == 3
                    assert envelope[2] is request.policy.native_policy_pin
                    assert set(_inline_payload(envelope)["policy"]) == {"temperature", "tool_choice"}
            if getattr(native_module, "HISTORY_PREAMBLE_BATCH_ENABLED", False):
                receipts = [(request.native_history_projection.frozen_preamble, value) for request, value in right_budgets
                            if request.native_history_projection is not None]
                assert receipts
                for request, value in right_budgets:
                    recipe = request.native_history_projection
                    if recipe is None:
                        continue
                    pin = recipe.frozen_preamble
                    assert pin is not None and value[3] == "[]"
                    if getattr(native_module, "MODEL_BATCH_SERIES_ENABLED", False):
                        assert recipe.settled_series is not None
                        leading, series = value[4]
                        assert leading[0] is pin.handle and series is recipe.settled_series.handle
                    else:
                        assert value[4][0] is pin.handle
                assert len({id(pin.handle) for pin, _ in receipts}) == 1
                assert len(preamble_sends) == 2 and all(pin is receipts[0][0] for pin in preamble_sends)
            if getattr(native_module, "MODEL_GENERATE_INPUT_ENABLED", False):
                assert not right_sends and len(retained_sends) == 2
                for request, layout in retained_sends:
                    right = request.messages.right
                    assert layout.active is right.batch.handle
                    if catalogue_preparations:
                        assert any(source is request and receipt.generation_input is not None
                                   and receipt.generation_input.source() is request
                                   for source, _, receipt in catalogue_budget_receipts)
                    else:
                        assert any(source is request for source, _ in right_budgets)
            else:
                assert len(right_sends) == 2 and all(len(value) == (5 if pinned_tools else 4) for _, value in right_sends)
                if pinned_tools:
                    assert all(request.native_tools is frozen and value[4] is frozen.handle and _inline_payload(value[1])["tools"] == []
                               for request, value in right_sends)
                for request, value in right_sends:
                    assert isinstance(request.messages, NativeRightMessages)
                    assert value[3] is request.messages.batch.handle
                    assert tuple(m["message_id"] for m in _inline_payload(value[1])["messages"]) == tuple(
                        m.message_id for m in request.messages.tail)
            assert not right_reads, "\n".join(right_reads)
        if expected_native:
            assert native_replays
            assert not replay_reads and all(not payload.materialized for payload in native_replays), "\n".join(replay_reads)
            assert native_parts and not part_reads and all(not parts.materialized for parts in native_parts), "\n".join(part_reads)

        if getattr(native_module, "HISTORY_SELECTION_ENABLED", False):
            assert selected_requests, "ordinary second turn must consume native selected history"
            assert not selected_reads and all(not messages.materialized for messages in selected_requests), "\n".join(trace for _, trace in selected_reads)
            assert not settled_reads, "\n".join(trace for _, trace in settled_reads)
        if getattr(native_module, "HISTORY_PROMPT_PLAN_ENABLED", False):
            assert len(native_context_plans) >= 2 and not portable_context_plans
            if getattr(native_module, "PROMPT_SURFACE_ENABLED", False):
                assert len(native_l1_surfaces) >= 2
                assert not native_prompt_surfaces, "native L1 assembly must not rebuild Python PromptIR"
                assert native_l1_surfaces[0][0] and native_l1_surfaces[0][1].preamble
                assert any(not cold and not surface.preamble for cold, surface in native_l1_surfaces[1:])
        if getattr(native_module, "HISTORY_RECORD_ACTION_ENABLED", False):
            assert len(native_closures) == 2 and all(kind is L1CloseKind.SETTLE for _, kind in native_closures)
            assert native_replies  # delivered output was recorded without reconstructing L1
        if getattr(native_module, "HISTORY_ACTIVE_RECORD_ENABLED", False):
            assert active_records and all(not record.materialized for record in active_records)
            assert not active_materializations, "\n".join(trace for _, trace in active_materializations)
            if getattr(native_module, "HISTORY_LEGACY_PREAMBLE_ENABLED", False):
                assert not active_reads, "\n".join(trace for _, trace in active_reads)
            else:
                assert all("legacy_dated_preamble" in trace for _, trace in active_reads), "\n".join(trace for _, trace in active_reads)


    else:
        assert not native_calls and python_encodes  # selected extension policy before native preparation


@pytest.mark.parametrize("native_streaming", [False, True])
@pytest.mark.parametrize("native_route", ["contiguous", "split", "direct"])
def test_native_model_host_through_runtime(native_module, tmp_path, monkeypatch, native_streaming, native_route):
    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    from pal.llm.shapes.openai_completion import OpenAICompletionCodec
    from pal.llm.endpoint_components import LLMEndpoint
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.shapes.base import ShapeContext
    from pal.llm.ir import PromptRegionIR, WireShape
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm import native_model_invocation, native_model_service

    def forbidden(*args, **kwargs):
        pytest.fail("native generation entered legacy Python frame/decoder path")

    monkeypatch.setenv("PAL_NATIVE_MODEL_SERVICE_PILOT", "1")
    native_projection = native_route != "contiguous"
    monkeypatch.setenv("PAL_NATIVE_MODEL_PROJECTION_PILOT", "1" if native_projection else "0")
    monkeypatch.setenv("PAL_NATIVE_MODEL_DIRECT_PILOT", "1" if native_route == "direct" else "0")
    wire = []
    sources = []
    recipes = []
    old_encode = OpenAICompletionCodec.encode
    old_prepare = NativeProjectionBridge.prepare
    old_sync = NativeModelHost.synchronize_left

    def observe_left(bridge, endpoint, request):
        sources.append(request)
        return old_prepare(bridge, endpoint, request)

    def observe_sync(host, endpoint, scope, preamble, batches, **kwargs):
        recipes.append(tuple(batches))
        return old_sync(host, endpoint, scope, preamble, batches, **kwargs)

    monkeypatch.setattr(NativeProjectionBridge, "prepare", observe_left)
    monkeypatch.setattr(NativeModelHost, "synchronize_left", observe_sync)
    budget_calls = []
    boundary_calls = []
    if native_route == "direct":
        monkeypatch.setattr(OpenAICompletionCodec, "encode", forbidden)
        original_message = native_model_service.semantic_message_to_payload
        def no_settled_json(message):
            if message.prompt_region == PromptRegionIR.SETTLED_HISTORY:
                raise AssertionError("native settled history was serialized through Python")
            return original_message(message)
        monkeypatch.setattr(native_model_service, "semantic_message_to_payload", no_settled_json)
        monkeypatch.setattr(native_model_invocation, "semantic_message_to_payload", no_settled_json)
        from dataclasses import replace
        from pal.llm import runtime as runtime_module
        from pal.llm.context_budget import UsageBoundary, message_fingerprint
        reference_estimate = runtime_module._estimate_request_tokens
        reference_boundaries = {}
        old_measure = NativeModelHost.measure_budget
        old_remember = NativeModelHost.remember_budget

        def reference_key(endpoint, scope, boundary, request):
            if isinstance(boundary, tuple):
                return (endpoint, scope, boundary, request.policy.tool_choice,
                        request.policy.thinking_level, request.policy.thinking_budget_tokens)
            return endpoint, scope, boundary

        def observe_budget(host, endpoint, scope, boundary, request, **kwargs):
            receipt = old_measure(host, endpoint, scope, boundary, request, **kwargs)
            reference = reference_boundaries.get(reference_key(endpoint, scope, boundary, request))
            tail = reference.tail(request) if reference is not None else None
            delta = replace(request, messages=tail, tools=(),
                request_instructions="" if request.request_instructions == reference.request_instructions
                else request.request_instructions) if tail is not None else request
            growth = reference_estimate(delta) if delta.messages or delta.tools or delta.request_instructions else 0
            baseline = reference.tokens if tail is not None else 0
            assert (receipt.estimate, receipt.growth, receipt.baseline, receipt.matched) == (growth + baseline, growth, baseline, tail is not None)
            budget_calls.append((request.native_history_projection, receipt))
            return receipt

        def observe_remember(host, endpoint, scope, boundary, request, response, tokens, **kwargs):
            with monkeypatch.context() as guard:
                if host.retains_usage_prefix:
                    assert kwargs["usage_prefix"].source() is request
                    guard.setattr(host, "_budget_value", forbidden)
                old_remember(host, endpoint, scope, boundary, request, response, tokens, **kwargs)
            reference_boundaries[reference_key(endpoint, scope, boundary, request)] = UsageBoundary(
                tuple(message_fingerprint(m) for m in (*request.messages, response)), request.tools,
                request.policy.reasoning_context, tokens, request.request_instructions)
            boundary_calls.append(tokens)

        monkeypatch.setattr(NativeModelHost, "measure_budget", observe_budget)
        monkeypatch.setattr(NativeModelHost, "remember_budget", observe_remember)
        monkeypatch.setattr(runtime_module, "_estimate_request_tokens", forbidden)
        monkeypatch.setattr(runtime_module, "message_fingerprint", forbidden)

    calls = []
    original_generate = NativeModelHost.generate

    def observe_generate(host, endpoint, request, response_id, **kwargs):
        seed = kwargs.get("generation_input")
        if seed is not None:
            assert seed.source() is request
            sources.append(request)
        calls.append((request, kwargs.get("left"), seed))
        return original_generate(host, endpoint, request, response_id, **kwargs)

    monkeypatch.setattr(NativeModelHost, "generate", observe_generate)
    monkeypatch.setattr(LLMEndpoint, "frames", forbidden)
    monkeypatch.setattr(OpenAICompletionCodec, "split", forbidden)
    monkeypatch.setattr(NativeModelHost, "next", forbidden)
    test_native_http_through_runtime(
        native_module, tmp_path, monkeypatch, "payload", True, True, True, True,
        True, True, True, True, True, True, native_streaming=native_streaming, capture_wire=wire,
        native_second_turn=native_route == "direct",
    )
    assert len(calls) == (2 if native_route == "direct" else 1)
    for right, left, seed in calls:
        assert (left is not None) is native_projection
        if native_projection:
            assert left.count > 0
            assert right.messages[left.count if seed is not None else 0].prompt_region not in {PromptRegionIR.STABLE_SYSTEM, PromptRegionIR.SETTLED_HISTORY}

    if native_route == "direct":
        assert budget_calls and len(boundary_calls) == 2
        assert any(recipe is not None and recipe.batches for recipe, _ in budget_calls)
        assert len(sources) == len(recipes) == 2
        assert not recipes[0] and recipes[1]
        references = []
        for full in sources:
            reference = old_encode(OpenAICompletionCodec(), full, ShapeContext(
                WireShape.OPENAI_COMPLETION, "test-local", "local", provider_id="test",
            )).payload
            if native_streaming:
                reference["stream"] = True
                reference["stream_options"] = {"include_usage": True}
            references.append(reference)
        assert wire == references


def test_oauth_http_assembly_is_above_generic_port():
    from pal.foundation.http_contracts import HttpChunk, HttpHead, ReceivedFraming
    from pal.llm.chatgpt import ChatGPTAuthService
    from pal.llm.secret_store import InMemorySecretStore
    from urllib.parse import parse_qs

    class Pool:
        closed = False
        def exchange(self, request, *, cancellation=None):
            assert request.method == "POST"
            assert dict(request.headers)["content-type"] == b"application/x-www-form-urlencoded"
            assert parse_qs(request.body.decode()) == {"grant_type": ["refresh_token"], "refresh_token": ["dummy test"]}
            yield HttpHead(200, (("x-request-id", b"dummy"),), ReceivedFraming.BYTES)
            yield HttpChunk(b'{"access_token":"offline"}')
        def close(self):
            self.closed = True

    pool = Pool()

    class Port:
        def open_pool(self):
            return pool

    service = ChatGPTAuthService(InMemorySecretStore(), http_port=Port())
    assert service._request("POST", "https://example.invalid/token", data={
        "grant_type": "refresh_token", "refresh_token": "dummy test"}) == {"access_token": "offline"}
    assert pool.closed


@pytest.mark.parametrize("mid_text", ["", "收到\0🙂"])
@pytest.mark.parametrize("stagnation", [False, True], ids=["acceptance-only", "stagnation"])
def test_default_native_real_tool_round_publishes_exact_result_pin(native_module, tmp_path, monkeypatch, mid_text, stagnation):
    """Native SSE -> native accepted IR -> decorated Facade -> native result and snapshot owner."""
    from pal.memory.native_turn_storage import NativeTurnTable
    from pal.memory.service import MemoryService
    from pal.shared.result_snapshot import NativeHistoryReferenceFacts

    if not getattr(native_module, "HISTORY_TOOL_MUTATION_ENABLED", False):
        pytest.skip("native tool result publication required")
    native_batch_pins = bool(getattr(native_module, "NATIVE_BATCH_PIN_ENABLED", False))
    from pal.llm.ir import LLMMessageIR, NativeTerminalParts, NativeToolCallSequence
    from tests.legacy_host.native_effect_values import ReceiptKind
    import tests.legacy_host.native_bridge as native_bridge
    pinned_output = bool(getattr(native_module, "NATIVE_ACCEPTED_OUTPUT_ENABLED", False))
    native_finalization = bool(getattr(native_module, "TURN_FINALIZATION_OWNER_ENABLED", False))
    if stagnation and not native_finalization:
        pytest.skip("native finalization owner required")
    native_position = bool(getattr(native_module, "TURN_POSITION_OWNER_ENABLED", False))
    native_rounds = []
    if native_position:
        from tests.legacy_host.turn_executor import TurnExecutor
        original_prepare = TurnExecutor.prepare_llm_round
        original_invoke = TurnExecutor.invoke_tool_effect

        def prepare(executor, effect, continuation, **kwargs):
            if kwargs.get("deferred"):
                number = kwargs["native_round"]
                continuation.llm_round_index = 999  # not an authority for this attempt
                prepared = original_prepare(executor, effect, continuation, **kwargs)
                assert prepared.index == continuation.llm_round_index == number
                native_rounds.append(number)
                return prepared
            return original_prepare(executor, effect, continuation, **kwargs)

        async def invoke(executor, effect, continuation, **kwargs):
            position = kwargs.get("native_position")
            if position is not None:
                assert (position.index, position.count, position.sequence) == (0, 1, 0)
                continuation.tool_batch_count = 999  # native observed sequence wins
                result = await original_invoke(executor, effect, continuation, **kwargs)
                assert continuation.tool_batch_count == 1
                return result
            return await original_invoke(executor, effect, continuation, **kwargs)

        monkeypatch.setattr(TurnExecutor, "prepare_llm_round", prepare)
        monkeypatch.setattr(TurnExecutor, "invoke_tool_effect", invoke)
    presentations = []
    if pinned_output:
        from pal.foundation.native_ir_pin import NativeIRPin
        read_output = NativeIRPin.read_accepted_output
        def present(pin, size, terminal):
            result = read_output(pin, size, terminal)
            presentations.append((terminal, result))
            return result
        def no_early_read(*_):
            raise AssertionError("accepted text read before its scheduled presentation")
        monkeypatch.setattr(NativeIRPin, "read_accepted_output", present)
        if getattr(native_module, "TERMINAL_ANSWER_CLASSIFICATION_ENABLED", False):
            monkeypatch.setattr(NativeIRPin, "read_response_text", no_early_read)
        if hasattr(native_module, "read_response_tool_value"):
            monkeypatch.setattr(NativeIRPin, "read_response_tool_call", no_early_read)
        # Exercise finalization on the answer following the published tool batch.
        from tests.legacy_host.turn_executor import TurnExecutor
        finalize = TurnExecutor._finalize_accepted_contribution
        async def final_round(executor, continuation, outcome):
            if continuation.tool_observations:
                if stagnation:
                    assert continuation.finalization_only
                else:
                    continuation.finalization_only = True
            return await finalize(executor, continuation, outcome)
        monkeypatch.setattr(TurnExecutor, "_finalize_accepted_contribution", final_round)
    diagnostic_captures = []
    if getattr(native_module, "HISTORY_DIAGNOSTIC_RIGHT_ENABLED", False):
        from tests.legacy_host.turn_executor import TurnExecutor
        from pal.memory.history_root import HistoryRoot
        from pal.memory.native_submission import NativeDiagnosticRight
        original_diagnostic = TurnExecutor._llm_failure_context

        def no_diagnostic_body(*args, **kwargs):
            raise AssertionError("successful native round read physical diagnostic R")

        def capture_diagnostic(executor, continuation):
            with monkeypatch.context() as patch:
                patch.setattr(HistoryRoot, "right_messages", no_diagnostic_body)
                context, pin = original_diagnostic(executor, continuation)
            assert pin is not None
            diagnostic_captures.append(context["llm_round_index"])
            return context, pin

        monkeypatch.setattr(TurnExecutor, "_llm_failure_context", capture_diagnostic)
        monkeypatch.setattr(NativeDiagnosticRight, "read", no_diagnostic_body)
    receipts = []
    advice = []
    original_receipt = native_bridge.effect_receipt
    old_ids = LLMMessageIR.tool_call_ids.fget
    def native_receipt(operation, terminal):
        receipt = original_receipt(operation, terminal)
        if operation == "accept":
            receipts.append(receipt[0])
        if operation == "invoke" and native_finalization:
            advice.append(terminal["finalization_required"])
            assert receipt[1][-1] is stagnation
        return receipt
    def no_native_ids(message):
        if native_batch_pins and type(message.parts) is NativeTerminalParts and message.native_response_pin is not None:
            raise AssertionError("accepted native batch sent Python call identities")
        return old_ids(message)
    monkeypatch.setattr(LLMMessageIR, "tool_call_ids", property(no_native_ids))
    monkeypatch.setattr(native_bridge, "effect_receipt", native_receipt)
    reads = []
    old_call_read = NativeToolCallSequence._read
    def actual_call(view, index):
        if index not in view._cache:
            reads.append(view.call_id_at(index))
        call = old_call_read(view, index)
        assert view.accepted_locator(index, call) == view.receipt.calls[index]
        # A separately authored value, even with equal fields, is not
        # authority to hash the native pin instead of its own arguments.
        from pal.shared.tool_protocol import ToolCallIR
        assert view.accepted_locator(index, ToolCallIR(call.call_id, call.name, call.arguments)) is None
        return call
    def no_terminal_parts(*args, **kwargs):
        raise AssertionError("native tool round materialized all terminal parts")
    monkeypatch.setattr(NativeTerminalParts, "_materialize", no_terminal_parts)
    monkeypatch.setattr(NativeToolCallSequence, "_read", actual_call)
    old = MemoryService.publish_native_l1_tool_result
    observed = []
    def forbidden(*args, **kwargs):
        raise AssertionError("native tool result used compatibility materialization")
    def publish(service, turn_id, result, *, rollback):
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden)
            patch.setattr(NativeTurnTable, "prepare", forbidden)
            patch.setattr(NativeHistoryReferenceFacts, "materialize", forbidden)
            receipt = old(service, turn_id, result, rollback=rollback)
        observed.append((receipt, result))
        return receipt
    monkeypatch.setattr(MemoryService, "publish_native_l1_tool_result", publish)
    monkeypatch.setattr(MemoryService, "append_l1_tool_result", forbidden)
    digest_observed = []
    if getattr(native_module, "TURN_STAGNATION_AUTHORED_ENABLED", False):
        from tests.legacy_host.tool_stagnation import NativeToolStagnationGuard
        if getattr(native_module, "TURN_STAGNATION_ACCEPTED_ENABLED", False):
            from tests.legacy_host.tool_stagnation import canonical_tool_signature_hash, canonical_result_fingerprint, ToolExecutionRecord
            from pal.core.runtime_config import RuntimeConfig
            from dataclasses import replace
            accepted = NativeToolStagnationGuard.observe_accepted
            def observe_pin(guard, turn, pin, part, call_id, payload):
                # Compare the actual receipt to the portable digest, with an
                # independent window; do not add observations to production.
                name, args = pin.read_tool_value(part, call_id)
                parity = NativeToolStagnationGuard(native_module, replace(RuntimeConfig.defaults(), stagnation_repeat_threshold=2))
                accepted(parity, turn, pin, part, call_id, payload)
                from tests.legacy_host.tool_stagnation import NativeStagnationDigestError, StagnationDigestCode
                with pytest.raises(NativeStagnationDigestError) as refused:
                    accepted(parity, turn, pin, part, "not-admitted", payload)
                assert refused.value.code == StagnationDigestCode.INVALID_LOCATOR
                signature = canonical_tool_signature_hash(name, args)
                verdict = parity.observe_batch(turn, [ToolExecutionRecord(turn, 1, signature, canonical_result_fingerprint(payload))])
                assert verdict.last_repeated and verdict.matched_window == (signature, signature)
                digest_observed.append(turn)
                return accepted(guard, turn, pin, part, call_id, payload)
            monkeypatch.setattr(NativeToolStagnationGuard, "observe_accepted", observe_pin)
            monkeypatch.setattr(NativeToolStagnationGuard, "observe_authored", forbidden)
            monkeypatch.setattr("tests.legacy_host.turn_executor.authored_tool_signature", forbidden)
        else:
            authored = NativeToolStagnationGuard.observe_authored
            def observe(guard, turn, signature, payload):
                digest_observed.append(turn)
                return authored(guard, turn, signature, payload)
            monkeypatch.setattr(NativeToolStagnationGuard, "observe_authored", observe)
        monkeypatch.setattr("tests.legacy_host.turn_executor.canonical_tool_signature_hash", forbidden)
        monkeypatch.setattr("tests.legacy_host.turn_executor.canonical_result_fingerprint", forbidden)
    wire = []
    test_native_http_through_runtime(native_module, tmp_path, monkeypatch, "payload",
        True, True, True, True, True, True, True, True, True, True,
        native_streaming=True, native_tool_round=True, native_tool_text=mid_text, default_profile=True, capture_wire=wire,
        native_stagnation=stagnation)
    if native_finalization:
        assert advice == [stagnation]
    if native_position:
        assert native_rounds == [1, 2]
    if getattr(native_module, "HISTORY_DIAGNOSTIC_RIGHT_ENABLED", False):
        assert diagnostic_captures == [1, 2]
    if stagnation:
        assert "Tool execution has been terminated." in json.dumps(wire[1], ensure_ascii=False)
    assert len(observed) == 1 and observed[0][0] is not None
    assert reads == ["native-call"]
    if pinned_output:
        if stagnation and not getattr(native_module, "MODEL_ROOT_INSTRUCTIONS_ENABLED", False):
            # Earlier shape images select the portable policy before submit.
            assert receipts == [ReceiptKind.NATIVE_ACCEPTED, ReceiptKind.ANSWER]
            assert all(item == (False, (mid_text, "tool_calls")) for item in presentations)
        else:
            assert receipts == [ReceiptKind.NATIVE_ACCEPTED, ReceiptKind.NATIVE_ACCEPTED]
            assert presentations[-1] == (True, ("native curl response", "stop"))
            assert all(item == (False, (mid_text, "tool_calls")) for item in presentations[:-1])
            if mid_text:
                assert len(presentations) == 2
    else:
        assert receipts == [ReceiptKind.NATIVE_BATCH if native_batch_pins else ReceiptKind.BATCH, ReceiptKind.ANSWER]
    result = observed[0][1]
    assert result.call_id == "native-call" and result.ok and result.snapshot_refs
    assert wire[1]["model"] == "local" and "preferred_model_id" not in wire[1]
    results = [message for message in wire[1]["messages"] if message.get("role") == "tool"]
    if getattr(native_module, "TURN_STAGNATION_AUTHORED_ENABLED", False):
        assert len(digest_observed) == 1
    assert len(results) == 1 and results[0]["tool_call_id"] == "native-call"
    assert any("native tool body" in part.get("text", "") for part in results[0]["content"])


def test_default_native_tool_context_batch_keeps_user_authority(native_module, tmp_path, monkeypatch):
    if not getattr(native_module, "HISTORY_TOOL_CONTEXT_ENABLED", False):
        pytest.skip("native tool context publication required")
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.native_turn_storage import NativeTurnTable
    from pal.memory.service import MemoryService
    from pal.memory.turn_storage import L1TurnProtocolError
    from pal.shared.result_snapshot import NativeHistoryReferenceFacts

    original = MemoryService.publish_native_l1_tool_contexts
    portable = MemoryService.publish_native_l1_user_contexts
    observed = []
    def forbidden(*args, **kwargs):
        raise AssertionError("native tool context materialized the history")
    def publish(service, turn_id, pin, groups):
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden)
            patch.setattr(NativeTurnTable, "prepare", forbidden)
            patch.setattr(NativeHistoryReferenceFacts, "materialize", forbidden)
            with pytest.raises(L1TurnProtocolError, match="group count"):
                original(service, turn_id, pin, (*groups, ()))
            assert original(service, turn_id, pin, groups)
            revision = service.active_l1_record(turn_id).revision
            assert original(service, turn_id, pin, groups)
            assert service.active_l1_record(turn_id).revision == revision
        actual = service.active_l1_turn(turn_id).messages[-1]
        expected = LLMMessageIR(MessageRole.USER, (TextPartIR("native authored context 继续"),),
            message_id="tool-context:native-call:0", semantic_kind="reference",
            metadata={"source_tool_call_id": "native-call", "source_tool_name": "call_tool",
                "nested": {"value": [1, "你"]}, "background_workflow_id": "native-context-fixture"})
        assert actual == expected
        observed.append(actual)
        return True
    def no_portable_context(service, turn_id, messages, **kwargs):
        assert not any(message.message_id.startswith("tool-context:") for message in messages)
        return portable(service, turn_id, messages, **kwargs)
    monkeypatch.setattr(MemoryService, "publish_native_l1_tool_contexts", publish)
    monkeypatch.setattr(MemoryService, "publish_native_l1_user_contexts", no_portable_context)
    wire = []
    test_native_http_through_runtime(native_module, tmp_path, monkeypatch, "payload",
        True, True, True, True, True, True, True, True, True, True,
        native_streaming=True, native_tool_round=True, native_tool_context=True,
        default_profile=True, capture_wire=wire)
    assert len(observed) == 1
    messages = wire[1]["messages"]
    index = next(i for i, message in enumerate(messages) if message.get("tool_call_id") == "native-call")
    assert messages[index + 1]["role"] == "user"
    assert any("native authored context 继续" in part.get("text", "") for part in messages[index + 1]["content"])


@pytest.mark.parametrize("input_path", ["registered", "mixed", "multipart", "cold"])
def test_native_channel_interjections_reach_real_followup_and_checkpoint(native_module, tmp_path, monkeypatch, input_path):
    import tests.legacy_host.native_effects as effects
    from pal.memory.persistence.journal import ResidentJournalStore
    from pal.shared import EventKind

    if not getattr(native_module, "HISTORY_INTERJECTION_ENABLED", False):
        pytest.skip("native interjection required")
    from pal.memory.service import MemoryService
    portable_begin = MemoryService.begin_l1_turn
    def guard_opening(service, turn_id, **kwargs):
        msg = kwargs.get("user_message")
        if getattr(native_module, "HISTORY_OPENING_ENABLED", False) and (
                kwargs.get("user_text") == "offline native HTTP test" or (msg and msg.text == "offline native HTTP test")):
            pytest.fail("Python constructed the native opening turn")
        return portable_begin(service, turn_id, **kwargs)
    monkeypatch.setattr(MemoryService, "begin_l1_turn", guard_opening)
    from tests.legacy_host.native_event_owner import NativeEventOwner
    from pal.shared import ChannelEnvelope
    registered = []
    register = NativeEventOwner.register_event

    def register_user(owner, event):
        if isinstance(event, ChannelEnvelope):
            registered.append((event.event.payload.text, event.opening_delivery_binding))
        return register(owner, event)

    monkeypatch.setattr(NativeEventOwner, "register_event", register_user)
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.ir import WireShape
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.shapes.base import ShapeContext
    from pal.llm.shapes.openai_completion import OpenAICompletionCodec, openai_tool_definition
    sources = []
    previous_prepare = NativeProjectionBridge.prepare

    def prepare(bridge, endpoint, request):
        sources.append(request)
        return previous_prepare(bridge, endpoint, request)

    monkeypatch.setattr(NativeProjectionBridge, "prepare", prepare)
    sends = []
    previous_request = NativeModelHost._request

    def encode(host, endpoint, request, timeout):
        value = previous_request(host, endpoint, request, timeout)
        sends.append((request, value))
        return value

    monkeypatch.setattr(NativeModelHost, "_request", encode)
    retained_sends = []
    original_generate = NativeModelHost.generate
    def observe_generation(host, endpoint, request, response_id, **kwargs):
        if host.retains_generate_input:
            assert kwargs["generation_input"].source() is request
            retained_sends.append((request, kwargs["layout"]))
            sources.append(request)
        return original_generate(host, endpoint, request, response_id, **kwargs)

    monkeypatch.setattr(NativeModelHost, "generate", observe_generation)
    pinned = getattr(native_module, "REGISTERED_INTERJECTION_BODY_ENABLED", False)
    published = []
    if pinned:
        publish = MemoryService.publish_registered_interjection
        def observe_publication(memory, turn_id, prefix, members, *, track_sources):
            published.append((turn_id, prefix, members))
            if input_path == "cold":
                return False  # A memory observer requires portable L1 publication.
            return publish(memory, turn_id, prefix, members, track_sources=track_sources)
        monkeypatch.setattr(MemoryService, "publish_registered_interjection", observe_publication)
        portable_input = effects.interjection_input
        def read_compatibility(envelope):
            assert input_path == "mixed" and envelope.event.payload.text == "second interjection"
            return portable_input(envelope)
        monkeypatch.setattr(effects, "interjection_input", read_compatibility)
        if input_path != "cold":
            monkeypatch.setattr(effects._RegisteredUserRoute, "restore", lambda *_: pytest.fail("read registered body into Python"))
            if getattr(native_module, "HISTORY_REGISTERED_OPENING_ENABLED", False):
                monkeypatch.setattr(effects._RegisteredUserRoute, "read_message",
                    lambda *_: pytest.fail("materialized the registered opening or prefix in Python"))
    if input_path == "mixed":
        from tests.legacy_host.native_bridge import NativeResidentBridge
        pin = NativeResidentBridge.pin_user_body
        def mixed(bridge, envelope):
            return None if envelope.event.payload.text == "second interjection" else pin(bridge, envelope)
        monkeypatch.setattr(NativeResidentBridge, "pin_user_body", mixed)
    if input_path == "multipart":
        from dataclasses import replace
        from pal.channel.ingress import ChannelIngressCompiler
        from pal.llm.ir import TextPartIR
        compile_input = ChannelIngressCompiler.compile
        def multipart(compiler, envelope):
            envelope = compile_input(compiler, envelope)
            message = envelope.event.payload
            if getattr(message, "text", None) == "second interjection":
                message = replace(message, parts=(TextPartIR("second "), TextPartIR("interjection")),
                                  metadata={"source_metadata": {"route": "测试"}})
                return replace(envelope, event=replace(envelope.event, payload=message))
            return envelope
        monkeypatch.setattr(ChannelIngressCompiler, "compile", multipart)
    original = effects.NativeRoundEffects._invoke
    async def interject(owner, active, *args, **kwargs):
        channel = owner.agent.context.require_port("channel:channel")
        endpoint = channel.get_endpoint(active.context.delivery_binding.endpoint.endpoint_id)
        for text in ("first interjection", "second interjection"):
            endpoint.accept_raw({"text": text}, event_kind=EventKind.USER_MESSAGE, reply_target={"session_id": "native-http"})
        async with asyncio.timeout(5):
            while len(owner._users) != 2:
                await asyncio.sleep(.001)
        if pinned:
            routes = [entry for entry in owner._users.values() if isinstance(entry, effects._RegisteredUserRoute)]
            assert len(routes) == (1 if input_path == "mixed" else 2)
        return await original(owner, active, *args, **kwargs)
    monkeypatch.setattr(effects.NativeRoundEffects, "_invoke", interject)
    if input_path != "cold":
        monkeypatch.setattr(effects, "prepare_interjection_batch", lambda *_: pytest.fail("Python assembled the native prefix"))
    wire = []
    test_native_http_through_runtime(native_module, tmp_path, monkeypatch, "payload",
        True, True, True, True, True, True, True, True, True, True, native_streaming=True,
        native_tool_round=True, default_profile=True, capture_wire=wire)
    assert [text for text, _ in registered] == ["offline native HTTP test", "first interjection", "second interjection"]
    assert all(binding is not None for _, binding in registered)
    if pinned:
        (turn_id, prefix, inline), = published
        assert prefix.count == 2 and len(inline) == (1 if input_path == "mixed" else 0)
        # Keep the detached snapshot beyond teardown. A different turn cannot consume it.
        table = native_module.HistoryTable(8)
        compatibility = ((inline[0][1], inline[0][0].message_id, inline[0][0].text, "{}"),) if inline else ()
        receipt = table.prepare_interjection(turn_id + "-foreign", (compatibility, True, "now", prefix.handle, 2), False)
        from pal.memory.native_turn_storage import TableCode
        assert receipt[0] == TableCode.STALE and "another turn" in receipt[1]
        from pal.memory.contracts import RegisteredInterjectionPrefix
        from pal.memory.native_turn_storage import native_turn_table_factory
        from pal.memory.turn_ir import L1TurnStore
        from pal.memory.turn_storage import InterjectionAppend
        store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
        store.begin(turn_id, user_text="opening")
        assert store.publish_native_context(turn_id, InterjectionAppend((), True, "now",
            RegisteredInterjectionPrefix(prefix.handle, 1)))
        assert store.get(turn_id).messages[-1].text == "first interjection"
        with pytest.raises(TypeError):
            table.prepare_interjection(turn_id, ((), True, "now", prefix.handle, 3), False)
    if getattr(native_module, "FROZEN_MODEL_TOOLS_ENABLED", False):
        assert len(wire) == 2
        if getattr(native_module, "MODEL_GENERATE_INPUT_ENABLED", False):
            assert len(retained_sends) == 2 and not sends
            for request, layout in retained_sends:
                assert layout.active is request.messages.right.batch.handle
        else:
            assert sends
        if getattr(native_module, "HISTORY_INTERJECTION_PROJECTION_ENABLED", False):
            from pal.llm.ir import NativeRightMessages
            if not retained_sends:
                assert len(sends) == 2 and all(isinstance(request.messages, NativeRightMessages) for request, _ in sends)
            assert "interjection_sources" not in json.dumps(wire)
            assert len(sources) == len(wire)
            context = ShapeContext(WireShape.OPENAI_COMPLETION, "test-local", "local", provider_id="test")
            for request, body in zip(sources, wire, strict=True):
                reference_wire = OpenAICompletionCodec().encode(request, context).payload
                assert body == {**reference_wire, "stream": True, "stream_options": {"include_usage": True}}
        frozen = (retained_sends or sends)[0][0].native_tools
        assert all(request.native_tools is frozen for request, _ in retained_sends)
        assert frozen is not None and frozen.definitions
        reference = [openai_tool_definition(tool) for tool in frozen.definitions]
        assert all(body["tools"] == reference for body in wire)
        for request, value in sends:
            assert request.native_tools is frozen and value[4] is frozen.handle
            assert _inline_payload(value[1])["tools"] == []
    expected = "first interjection\n\nsecond interjection"
    messages = wire[1]["messages"]
    assert any(m["role"] == "user" and expected in "".join(p.get("text", "") for p in m["content"])
               for m in messages if isinstance(m.get("content"), list))
    journal = ResidentJournalStore(tmp_path / "runtime", read_only=True)
    try:
        turns = journal.read()["modules"]["memory"]["payload"]["l1_turns"]
        merged, = (m for turn in turns for m in turn["messages"] if m["semantic_kind"] == "user_interjection")
        assert "".join(p["text"] for p in merged["parts"]) == expected
        assert [s["conversation_text"] for s in merged["metadata"]["interjection_sources"]] == expected.split("\n\n")
        if input_path == "multipart":
            assert merged["metadata"]["interjection_sources"][1]["metadata"]["source_metadata"] == {"route": "测试"}
    finally:
        journal.close()


def test_native_preflight_failure_delivers_terminal_and_next_turn_recovers(native_module, tmp_path, monkeypatch, caplog):
    from pal.llm.runtime import LLMRuntime, LLMRequestPreparationError

    async def run():
        wizard = WizardService()
        provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
        RuntimeSettingRepository().set_active_llm_endpoint_id("stub-stub-model")
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True)
        endpoint = _MemoryEndpoint(endpoint=EndpointConfig(endpoint_id="memory_preflight_failure",
                                   channel_kind="memory", binding_key="memory://preflight-failure"))
        handle.channel_runtime.register_endpoint(endpoint)
        app = PalRuntimeApp(handle)
        original = LLMRuntime.preflight
        calls = 0

        async def fail_once(runtime, request):
            nonlocal calls
            calls += 1
            if calls == 1:
                raise LLMRequestPreparationError("fixture preflight rejection")
            return await original(runtime, request)

        monkeypatch.setattr(LLMRuntime, "preflight", fail_once)
        task = asyncio.create_task(app.run())
        try:
            async with asyncio.timeout(15):
                while not handle.core.bridge.snapshot()["serving"] or not handle.core._started:
                    await asyncio.sleep(.01)
                endpoint.accept_raw({"text": "first"}, event_kind=EventKind.USER_MESSAGE,
                                    reply_target={"session_id": "preflight"})
                while not endpoint.sent_replies or handle.core.bridge.snapshot()["phase"] != "idle":
                    await asyncio.sleep(.01)
                assert len(endpoint.sent_replies) == 1
                assert "generation was not submitted" in endpoint.sent_replies[0]
                assert "fixture preflight rejection" in endpoint.sent_replies[0]
                assert "fixture preflight rejection" in caplog.text
                endpoint.accept_raw({"text": "second"}, event_kind=EventKind.USER_MESSAGE,
                                    reply_target={"session_id": "preflight"})
                while len(endpoint.sent_replies) < 2 or handle.core.bridge.snapshot()["phase"] != "idle":
                    await asyncio.sleep(.01)
                assert "fixture preflight rejection" not in endpoint.sent_replies[1]
                assert calls >= 2
        finally:
            if not task.done():
                task.cancel()
            try:
                await task
            except asyncio.CancelledError:
                pass

    asyncio.run(run())
