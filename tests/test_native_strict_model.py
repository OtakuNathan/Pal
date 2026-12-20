"""The complete native image never falls through to provider Python."""
import asyncio
from dataclasses import replace

import pytest

from pal.llm.contracts import LLMPreflightRequest, collect_generation
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import GenerationPolicyIR, LLMFinishReason, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR, WireShape
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelError, NativeModelHost, SubmissionExtent
from pal.llm.runtime import EndpointResolver, LLMRequestPreparationError, LLMRuntime
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import Settings, endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_vision_projection import LocalImageProvider


def test_complete_native_profile_is_required(tmp_path):
    from tests.legacy_host.native_profile import select_native_profile
    from tests.test_native_profile import module
    base = module()
    assert not select_native_profile(base, tmp_path, {}).model_required
    complete = module(MODEL_API_KEY_ACCESS_ENABLED=1, MODEL_SUBSCRIPTION_ACCESS_ENABLED=1,
                      MODEL_SECRET_STORE_ENABLED=1, MODEL_VISION_PROJECTION_ENABLED=1)
    assert select_native_profile(complete, tmp_path, {}).model_required


def test_native_only_generation_compiles_then_admits_or_explicitly_refuses(native_module, monkeypatch, tmp_path):
    fixture = LocalImageProvider(WireShape.OPENAI_RESPONSE)
    host = NativeModelHost(native_module)
    monkeypatch.setenv("PAL_STRICT_NATIVE_FIXTURE", "synthetic-key")

    def forbidden(*_, **__):
        pytest.fail("complete native profile cannot enter the portable provider path")

    host.configure_secrets(tmp_path)
    monkeypatch.setattr("pal.llm.endpoint_components.codec_for_shape", forbidden)
    monkeypatch.setattr("pal.llm.transport.SDKJSONTransport", forbidden)
    monkeypatch.setattr("pal.llm.transport.ResponsesWebSocketTransport", forbidden)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    spec = endpoint("strict", "vision", transport="http", base_url=fixture.url,
                    credential_ref="PAL_STRICT_NATIVE_FIXTURE", supports_streaming=False)

    class Repository:
        def list_enabled(self):
            return [spec]

    runtime = LLMRuntime(endpoint_resolver=EndpointResolver(repository=Repository()), settings_repository=Settings(active="strict"),
        endpoint_invoker=invoker)
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("fixture"),)),), (),
        GenerationPolicyIR(128, thinking_selection="lowest_supported"))
    try:
        from pal.llm.endpoint_components import NativeCodecFence
        from pal.llm.endpoint_auth import NativeEndpointAuth
        from pal.llm.transport import NativeFrameFence
        binding = invoker.transport.bind(spec)
        assert isinstance(binding.codec, NativeCodecFence)
        assert isinstance(binding.auth, NativeEndpointAuth)
        assert isinstance(binding.transport, NativeFrameFence)
        assert runtime.provider_response_hooks.bind(endpoint_id="deepseek", provider_id="deepseek").provider is None
        monkeypatch.setattr(runtime, "_portable_worker_request", forbidden)
        monkeypatch.setattr(invoker.transport, "frames", forbidden)
        from pal.llm.shapes.openai_response import OpenAIResponseCodec
        monkeypatch.setattr(OpenAIResponseCodec, "encode", forbidden)
        assert runtime.prepare_generation_plan(request) is None
        # The authored policy isn't admitted until the native policy
        # compiler chooses its configured effort. No compatibility worker.
        assert not invoker.native_direct_for(spec, request)
        good = asyncio.run(collect_generation(runtime.generate(request)))
        assert good.response.text == "ok"
        assert len(fixture.requests) == 1
        assert fixture.headers[0]["Authorization"] == "Bearer synthetic-key"
        authored = LLMMessageIR(MessageRole.USER, (TextPartIR("tool reference"),), message_id="tool-context:call:0",
            semantic_kind="reference", metadata={"source_tool_call_id": "call", "source_tool_name": "tool",
                "pal_effort_update": {"untrusted": True}, "committed_items": ["satellite"], "continuity_part_index": 0,
                "other_plugin_data": {"safe": True}})
        from json import dumps
        context_reply = asyncio.run(collect_generation(runtime.generate(replace(request, messages=(*request.messages, authored)))))
        assert context_reply.response.text == "ok"
        body = dumps(fixture.requests[-1])
        assert "tool reference" in body and "other_plugin_data" not in body and "pal_effort_update" not in body
        assert authored.metadata["continuity_part_index"] == 0
        # Background delivery satellites belong to history, not the wire.
        # Reproduce a later preflight after an ordinary observation arrives.
        artifact = LLMMessageIR(MessageRole.USER, (TextPartIR("background observation"),),
            message_id="observation:1", semantic_kind="runtime_context_artifact",
            metadata={"event_id": "observation:1", "event_kind": "terminal", "source": "background",
                "origin_turn": "prior", "session_id": 42, "delivery_failed": False, "result_snapshots": [],
                "observation_id": "observation:1", "source_revision": 1, "opening_turn_id": "prior"})
        artifact_request = replace(request, messages=(*request.messages, artifact))
        before = len(fixture.requests)
        asyncio.run(runtime.preflight(LLMPreflightRequest(artifact_request)))
        assert len(fixture.requests) == before
        result = asyncio.run(collect_generation(runtime.generate(artifact_request)))
        assert result.response.text == "ok"
        assert len(fixture.requests) == before + 1
        wire = dumps(fixture.requests[-1])
        assert "background observation" in wire
        assert not any(key in wire for key in artifact.metadata)
        assert artifact.metadata["session_id"] == 42
        for local in (replace(artifact, semantic_kind="user_request"),
                      replace(artifact, metadata={**artifact.metadata, "new_owner_field": {"nested": True}})):
            candidate = replace(request, messages=(local,))
            before = len(fixture.requests)
            asyncio.run(runtime.preflight(LLMPreflightRequest(candidate)))
            assert len(fixture.requests) == before
            assert asyncio.run(collect_generation(runtime.generate(candidate))).response.text == "ok"
            assert not any(key in dumps(fixture.requests[-1]) for key in local.metadata)
        for invalid in (replace(artifact, role=MessageRole.ASSISTANT),
                        replace(artifact, metadata={"preserve_replay_for_output_recovery": True})):
            with pytest.raises(LLMRequestPreparationError, match="history_features"):
                asyncio.run(runtime.preflight(LLMPreflightRequest(replace(request, messages=(invalid,)))))
        malformed = replace(authored, message_id="tool-context:other:0")
        mismatch = asyncio.run(collect_generation(runtime.generate(replace(request, messages=(malformed,)))))
        assert mismatch.response.finish_reason is LLMFinishReason.ERROR
        # The request owner's local data is not a provider extension and
        # cannot affect native route selection, budget, or outgoing bytes.
        annotated = replace(request,
            messages=(replace(request.messages[0], metadata={"future_message_owner_data": {"detail": "kept locally"}}),),
            metadata={"future_owner_data": {"diagnostic": "not model input"}})
        before = len(fixture.requests)
        original_advice = asyncio.run(runtime.preflight(LLMPreflightRequest(request)))
        annotated_advice = asyncio.run(runtime.preflight(LLMPreflightRequest(annotated)))
        assert annotated_advice.breakdown == original_advice.breakdown
        assert len(fixture.requests) == before
        accepted = asyncio.run(collect_generation(runtime.generate(annotated)))
        assert accepted.response.text == "ok"
        assert len(fixture.requests) == before + 1
        assert fixture.requests[-1] == fixture.requests[0]
        assert annotated.metadata["future_owner_data"]["diagnostic"] == "not model input"
        assert annotated.messages[0].metadata["future_message_owner_data"]["detail"] == "kept locally"
        # A prior provider response can carry an opaque owner diagnostic
        # without refusing the next real generation or leaking it to wire.
        previous = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("prior answer"),),
            metadata={"provider_response_metadata": {"container": {"id": "owner-only-diagnostic"}}})
        follow = replace(request, messages=(*request.messages, previous,
            LLMMessageIR(MessageRole.USER, (TextPartIR("next question"),))))
        replied = asyncio.run(collect_generation(runtime.generate(follow)))
        assert replied.response.text == "ok"
        assert "prior answer" in dumps(fixture.requests[-1])
        assert "owner-only-diagnostic" not in dumps(fixture.requests[-1])
        with pytest.raises(NativeModelError) as error:
            invoker.encode_request(spec, request)
        assert error.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
    finally:
        runtime.close()
        fixture.close()



@pytest.mark.parametrize("directory", ["models", "providers", "endpoints"])
def test_native_hook_discovery_refuses_python_without_executing_it(tmp_path, directory):
    from pal.llm.model_hooks import ModelHookError, ModelHookRegistry
    from pal.llm.response_hooks import ProviderResponseHookRegistry
    from pal.llm.response_hook_contracts import ProviderResponseHookError
    root = tmp_path / "llm" / directory
    root.mkdir(parents=True)
    sentinel = tmp_path / "executed"
    (root / "authored.py").write_text(f"from pathlib import Path\nPath({str(sentinel)!r}).touch()\n")
    if directory == "models":
        with pytest.raises(ModelHookError, match="model image hooks"):
            ModelHookRegistry.load(tmp_path, native_only=True)
    else:
        with pytest.raises(ProviderResponseHookError, match="response image hooks"):
            ProviderResponseHookRegistry.load(tmp_path, native_only=True)
    assert not sentinel.exists()


@pytest.mark.parametrize("manifest", [
    {"assembly": "../outside", "replay_contract": "v1"},
    {"assembly": "good", "common_strategy": "x/y", "replay_contract": "v1"},
    {"assembly": "good"},
    {"assembly": "good", "replay_contract": "v1", "features": ["unsupported_host_mechanism"]},
    {"assembly": "good", "replay_contract": "v1", "options": []},
])
def test_native_model_image_manifest_is_data_only(manifest):
    from pal.llm.endpoint_spec import LLMEndpointSpec, LLMEndpointSpecError
    with pytest.raises(LLMEndpointSpecError, match="native_model"):
        LLMEndpointSpec.from_value(endpoint(capabilities_blob={"native_model": manifest}))


def test_native_model_image_replay_contract_fences_changes():
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.effort_updates import effort_route_changed
    from pal.llm.endpoint_components import compile_endpoint_codec
    from pal.llm.transport_contracts import LLMTransportError
    def spec(image, contract):
        return LLMEndpointSpec.from_value(endpoint(capabilities_blob={"native_model": {
            "assembly": image, "replay_contract": contract, "common_strategy": "common_strategies",
        }}))
    old, compatible, incompatible = spec("assembly_a", "same-v1"), spec("assembly_b", "same-v1"), spec("assembly_b", "new-v2")
    assert not effort_route_changed(old, compatible)
    assert effort_route_changed(old, incompatible)
    with pytest.raises(LLMTransportError, match="portable composition"):
        compile_endpoint_codec(old)


@pytest.mark.parametrize("native_settings", [False, True])
def test_native_declared_strategy_image_hot_refresh_without_core_restart(native_module, monkeypatch, tmp_path, native_settings):
    import json
    import threading
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from pathlib import Path
    from dataclasses import replace
    from tests.test_native_response_markers import marker_messages
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.transport_contracts import LLMTransportError

    if not (Path(native_module.__file__).parent / "pal_model_fixture_strategy.so").is_file():
        pytest.skip("independent test strategy image required")
    seen = []
    selected = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            data = self.rfile.read(int(self.headers["Content-Length"]))
            if self.path.endswith("input_tokens"):
                value = {"object":"response.input_tokens","input_tokens":120}
            else:
                seen.append(data)
                value = {"id":"fixture","model":"gpt-6.2-sol","status":"completed","output":[{"type":"message",
                    "role":"assistant","content":[{"type":"output_text","text":"ok"}]}],"usage":{"input_tokens":120,"output_tokens":1}}
            body = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    monkeypatch.setenv("PAL_NATIVE_MANIFEST_TEST", "synthetic")
    host.configure_secrets(tmp_path)
    prepare = host.prepare_endpoint_plan
    def local(config):
        selected.append((config.model_assembly, config.common_strategy))
        return prepare(replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1"))
    monkeypatch.setattr(host, "prepare_endpoint_plan", local)

    def spec(strategy, replay="fixture-v1"):
        return endpoint("manifest", "gpt-6.2-sol", transport="http", supports_streaming=False,
            credential_ref="PAL_NATIVE_MANIFEST_TEST", capabilities_blob={"prompt_cache":{"mode":"explicit"},
                "native_model":{"assembly":"default_assembly","common_strategy":strategy,"replay_contract":replay}})

    class Repository:
        current = spec("common_strategies")
        def list_enabled(self):
            return [self.current]

    repo = Repository()
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: pytest.fail("portable credential")),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    if native_settings:
        from pal.llm.native_settings import NativeRuntimeSettingsRepository
        from tests.test_native_model_settings import prepare_database
        settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "catalog.sqlite"))
        settings.set_active_llm_endpoint_id("manifest")
    else:
        settings = Settings(active="manifest")
    runtime = LLMRuntime(endpoint_resolver=EndpointResolver(repository=repo),
        settings_repository=settings, endpoint_invoker=invoker)
    request = LLMRequestIR(marker_messages(), (), GenerationPolicyIR(128), logical_scope_id="manifest-scope")
    try:
        first = asyncio.run(collect_generation(runtime.generate(request)))
        assert first.response.text == "ok"
        repo.current = spec("fixture_strategy")
        runtime.refresh_llm_endpoints()
        assert runtime.cache_profile_generation == 2
        second = asyncio.run(collect_generation(runtime.generate(request)))
        assert second.response.text == "ok"
        assert len(seen) == 2
        assert seen[0].count(b'"prompt_cache_breakpoint"') > seen[1].count(b'"prompt_cache_breakpoint"') == 1
        assert ("default_assembly", "common_strategies") in selected
        assert ("default_assembly", "fixture_strategy") in selected
        repo.current = spec("fixture_strategy", replay="incompatible-v2")
        with pytest.raises(ValueError, match="Replay-affecting"):
            runtime.refresh_llm_endpoints()
    finally:
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_staged_bunshin_manager_inherits_native_model_profile(native_module, tmp_path):
    """A real staged plugin must launch the same semantic model service."""
    from tests.legacy_host.service import compose_runtime
    from pal.wizard import WizardService
    from tests.test_bootstrap_and_repositories import _local_sidecar_bind_available

    if not _local_sidecar_bind_available():
        pytest.skip("local sidecar socket unavailable")
    import importlib
    import sys
    stable_names = ("pal.bunshin", "pal.bunshin.contracts", "pal.bunshin.role_root",
                    "pal.bunshin.llm_output_budget", "pal.bunshin.native_role_attempt")
    stable = {name: importlib.import_module(name) for name in stable_names}
    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(tmp_path)

    async def run():
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True)
        try:
            assert handle.core.context.native_model_service is True
            from pal.llm.native_endpoint_catalog import NativeLLMEndpointRepository
            from pal.llm.endpoint_spec import LLMEndpointSpec
            assert isinstance(handle.llm_runtime.endpoint_resolver.repository, NativeLLMEndpointRepository)
            from pal.llm.native_usage import NativeUsageLedger
            assert isinstance(handle.llm_runtime.usage_ledger, NativeUsageLedger)
            assert all(isinstance(row, LLMEndpointSpec) for row in handle.llm_runtime.endpoint_resolver.endpoints)
            record = next(row for row in handle.plugin_host.list_plugins() if row["plugin_id"] == "bunshin")
            assert record["attached"], record.get("last_error")
            manager = handle.core.context.module_registry.require("bunshin").ports["bunshin"]
            health = manager._require_manager()
            assert health["llm_model_service"] == "native_role_v1" and health["native_memory_checks"] is True
            assert all(sys.modules.get(name) is module for name, module in stable.items())
            facade = sys.modules["pal.bunshin.capabilities"]
            outcome = handle.plugin_host.reattach("bunshin")
            assert outcome["status"] == "ok", outcome
            replacement = handle.core.context.module_registry.require("bunshin").ports["bunshin"]
            assert replacement is not manager
            replacement_health = replacement._require_manager()
            assert replacement_health["llm_model_service"] == "native_role_v1" and replacement_health["native_memory_checks"] is True
            assert replacement_health["manager_pid"] != health["manager_pid"]
            assert sys.modules["pal.bunshin.capabilities"] is not facade
            assert all(sys.modules.get(name) is module for name, module in stable.items())
        finally:
            await handle.stop_async()
        assert all(sys.modules.get(name) is module for name, module in stable.items())

    try:
        asyncio.run(run())
    finally:
        provisioned.database.close()


@pytest.mark.parametrize("shape", list(WireShape))
def test_native_skill_and_compact_owner_metadata_do_not_refuse_history(native_module, tmp_path, monkeypatch, shape):
    from pal.llm.native_model_invocation import NativeRouteReason
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
    from pal.llm.ir import PromptRegionIR, authored_tool_context

    fixture = LocalImageProvider(shape)
    host = NativeModelHost(native_module)
    monkeypatch.setenv("PAL_STRICT_HISTORY_FIXTURE", "synthetic-key")
    host.configure_secrets(tmp_path)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "unused"),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    provider = {WireShape.ANTHROPIC_MESSAGES: "anthropic", WireShape.GEMINI_INTERACTIONS: "google"}.get(shape, "openai")
    spec = endpoint("strict-history", "vision", provider=provider, wire_shape=shape.value, transport="http",
                    base_url=fixture.url, credential_ref="PAL_STRICT_HISTORY_FIXTURE",
                    supports_streaming=False, capabilities_blob={"prompt_cache": {"enabled": False}})
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings(active=spec.endpoint_id),
                         endpoint_invoker=invoker)
    skill = LLMMessageIR(MessageRole.USER, (TextPartIR("skill manual"),), message_id="tool-context:call-fixture:0",
        semantic_kind="runtime_context_skill", metadata={"pal_authored": True, "skill_id": "fixture", "title": "manual",
        "source_tool_call_id": "call-fixture", "source_tool_name": "read_skill",
        "pal_effort_update": {"not_a_provider_marker": True}}, prompt_region=PromptRegionIR.SETTLED_HISTORY)
    summary = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("compact continuity"),), semantic_kind="runtime_context_summary",
        message_id="summary", metadata={"schema": "pal.compaction.continuity.v1", "kind": "pal", "summary": {"summary": "continuity"},
        "continuity": {}, "conversation_history": {}, "memory_candidates": [], "result_snapshots": []},
        prompt_region=PromptRegionIR.SETTLED_HISTORY)
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("follow-up"),))
    assert authored_tool_context(skill)
    request = LLMRequestIR((summary, skill, user), (), GenerationPolicyIR(128))
    try:
        store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
        turn = L1TurnIR("skill-context", (skill,), L1TurnState.SETTLED)
        store.append(turn)
        batch = store.native_projection_batch(turn)
        assert batch is not None and batch.facts is not None and not batch.facts.effort_update
        assert store.get(turn.turn_id).messages[0].metadata == skill.metadata
        assert invoker.native_model_route(spec, request) is NativeRouteReason.DIRECT
        assert not fixture.requests
        asyncio.run(runtime.preflight(LLMPreflightRequest(request)))
        assert not fixture.requests
        outcome = asyncio.run(collect_generation(runtime.generate(request)))
        assert outcome.response.text == "ok"
        import json
        body = json.dumps(fixture.requests[-1])
        assert "skill manual" in body and "compact continuity" in body
        for field in ("pal_authored", "skill_id", "source_tool_call_id", "source_tool_name", "pal_effort_update",
                      "memory_candidates", "conversation_history", "result_snapshots", "pal.compaction.continuity.v1"):
            assert f'"{field}"' not in body
        forged = replace(skill, message_id="not-a-tool-context")
        annotated_summary = replace(summary, metadata={**summary.metadata, "new_owner_data": 1})
        assert invoker.native_model_route(spec, replace(request, messages=(forged, user))) is NativeRouteReason.HISTORY
        assert invoker.native_model_route(spec, replace(request, messages=(annotated_summary, user))) is NativeRouteReason.DIRECT
        assert asyncio.run(collect_generation(runtime.generate(replace(request, messages=(annotated_summary, user))))).response.text == "ok"
        assert "new_owner_data" not in json.dumps(fixture.requests[-1])
    finally:
        runtime.close()
        fixture.close()


@pytest.mark.parametrize("shape", list(WireShape))
def test_generated_closure_admits_next_turn_without_materializing_history(native_module, tmp_path, monkeypatch, shape):
    from pal.llm.ir import NativeHistoryProjection, NativeProjectedMessages, PromptRegionIR, ReplayEnvelope
    from pal.llm.native_model_invocation import NativeRouteReason
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnStore
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

    fixture = LocalImageProvider(shape)
    host = NativeModelHost(native_module)
    monkeypatch.setenv("PAL_STRICT_CLOSURE_FIXTURE", "synthetic-key")
    host.configure_secrets(tmp_path)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "unused"),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    provider = {WireShape.ANTHROPIC_MESSAGES: "anthropic", WireShape.GEMINI_INTERACTIONS: "google"}.get(shape, "openai")
    spec = endpoint("closure-history", "vision", provider=provider, wire_shape=shape.value, transport="http",
                    base_url=fixture.url, credential_ref="PAL_STRICT_CLOSURE_FIXTURE",
                    supports_streaming=False, capabilities_blob={"prompt_cache": {"enabled": False}})
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings(active=spec.endpoint_id),
                         endpoint_invoker=invoker)
    opening = LLMMessageIR(MessageRole.USER, (TextPartIR("inspect fixture"),), message_id="opening")
    call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("closure-call", "inspect_fixture", {}),), message_id="call")
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("closure-call", "inspect_fixture", "fixture result"),), message_id="result")
    settled = L1TurnIR("settled-tool", (opening, call, result)).settle()
    closure = settled.messages[-1]
    assert closure.semantic_kind == "runtime_generated_closure" and closure.metadata == {"pal_authored": True}
    right = LLMMessageIR(MessageRole.USER, (TextPartIR("follow-up after interrupted tool round"),),
                         message_id="next", prompt_region=PromptRegionIR.ACTIVE_INPUT)
    request = LLMRequestIR((*settled.messages, right), (), GenerationPolicyIR(128))
    try:
        assert invoker.native_model_route(spec, request) is NativeRouteReason.DIRECT
        store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
        store.append(settled)
        batch = store.native_projection_batch(settled)
        assert batch is not None and batch.facts is not None

        def forbidden():
            pytest.fail("retained closure history materialized in Python")

        view = NativeProjectedMessages((), (batch,), (right,), forbidden)
        retained = replace(request, messages=view,
                           native_history_projection=NativeHistoryProjection(0, (batch,), view))
        assert invoker.native_model_route(spec, retained) is NativeRouteReason.DIRECT
        assert not fixture.requests
        asyncio.run(runtime.preflight(LLMPreflightRequest(retained)))
        assert not fixture.requests
        outcome = asyncio.run(collect_generation(runtime.generate(retained)))
        assert outcome.response.text == "ok"
        import json
        body = json.dumps(fixture.requests[-1])
        assert "Tool interaction closed without a further assistant reply." in body
        assert "pal_authored" not in body
        assert not view.materialized

        for invalid in (
            replace(closure, role=MessageRole.USER),
            replace(closure, metadata={"pal_authored": False}),
            replace(closure, replay=ReplayEnvelope(shape, spec.endpoint_id, spec.model_id, {})),
        ):
            bad = replace(request, messages=(invalid, right))
            assert invoker.native_model_route(spec, bad) is NativeRouteReason.HISTORY
            bad_turn = L1TurnIR("bad-" + str(id(invalid)), (invalid,), settled.state)
            store.append(bad_turn)
            assert store.native_projection_batch(bad_turn) is None
        for annotation in (replace(closure, semantic_kind="assistant_reply"),
                           replace(closure, metadata={"pal_authored": True, "new_owner_field": 1})):
            assert invoker.native_model_route(spec, replace(request, messages=(annotation, right))) is NativeRouteReason.DIRECT
            annotated_turn = L1TurnIR("annotation-" + str(id(annotation)), (annotation,), settled.state)
            store.append(annotated_turn)
            assert store.native_projection_batch(annotated_turn) is not None
            assert store.get(annotated_turn.turn_id).messages == annotated_turn.messages
    finally:
        runtime.close()
        fixture.close()


def test_strict_compact_checks_endpoint_before_touching_source_or_successor(native_module, tmp_path, monkeypatch):
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    try:
        spec = endpoint("compact", "gpt-6.2-sol", provider="openai", wire_shape="openai_response",
                        capabilities_blob={"prompt_cache": {"enabled": False}, "compaction_strategy": "openai_responses"},
                        base_url="https://api.openai.com/v1", transport="http")
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: pytest.fail("unexpected credential lookup")), native_model_host=host, native_model_auto=True, native_model_required=True,
            native_projection_bridge=NativeProjectionBridge(host, direct=True))
        runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings("compact"), endpoint_invoker=invoker)
        source = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("source"),)),), (), GenerationPolicyIR(128))
        successor = replace(source, messages=(LLMMessageIR(MessageRole.USER, (TextPartIR("pending"),)),))
        checked = []

        def refuse(endpoint, request=None, **kwargs):
            checked.append((endpoint.endpoint_id, request))
            return False

        monkeypatch.setattr(runtime, "_native_direct_for", refuse)
        with pytest.raises(LLMRequestPreparationError, match="native-only compact route is not admitted"):
            asyncio.run(runtime.acompact_native(source, next_request=successor))
        assert checked == [("compact", None)]
    finally:
        host.close()


@pytest.mark.parametrize("declared,allowed,persisted,default,expected", [
    (("high", "low"), ("low", "high"), "low", "high", (0, "low", False)),
    (("high", "low"), ("low", "high"), "old", "low", (0, "low", True)),
    (("high", "low"), None, "", "obsolete", (0, "high", True)),
    (("medium",), ("low", "high"), "", "medium", (1, None, False)),
    (("unknown",), None, "", "", (1, None, False)),
    ((), None, "", "", (0, None, False)),
])
def test_native_model_effort_setting_value_contract(native_module, declared, allowed, persisted, default, expected):
    host = NativeModelHost(native_module)
    try:
        assert host.resolve_effort_setting is not None
        assert host.resolve_effort_setting((declared, allowed, persisted, default)) == expected
    finally:
        host.close()
