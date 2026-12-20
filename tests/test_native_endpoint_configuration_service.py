"""Native configuration publication and refresh against portable runtime semantics."""
from __future__ import annotations

from peewee import SqliteDatabase
import pytest

from pal.core.runtime_config import RuntimeConfig
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.models import PalRuntimeSettingModel
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR, ThinkingLevel
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.native_model_service import (
    BudgetCode, NativeBudgetError, NativeBudgetLimits, NativeCatalogueBudgetLimits, NativeCatalogCode, NativeEndpointConfig,
    NativeModelError, NativeModelHost, NativeCompactPreparation, SubmissionExtent,
)
from pal.llm.native_settings import NativeRuntimeSettingsRepository
from pal.llm.repository import RuntimeSettingRepository
from pal.llm.runtime import EndpointResolver, LLMRuntime, LLMRequestPreparationError
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_model_settings import prepare_database


def facts(key, *, digest="d", origin="origin", levels=("low", "high"), relation=()):
    return (key, digest, origin, False, bool(relation), bool(relation), relation, levels)


def test_native_catalog_generation_and_replay_guard(native_module):
    host = NativeModelHost(native_module)
    try:
        first = host.configure_catalog(0, (facts("a"), facts("b")))
        assert first.code is NativeCatalogCode.OK
        assert (first.generation, first.before, first.count, first.added, first.removed) == (1, 0, 2, ("a", "b"), ())
        assert not first.keepalive_cleared and not first.transports_retired
        assert host.configure_catalog(0, ()).code is NativeCatalogCode.STALE
        assert host.configure_catalog(1, (facts("a"), facts("a"))).code is NativeCatalogCode.INVALID
        for invalid in (facts("a", origin="other"), facts("a", levels=("low",)),
                        facts("a", relation=(("high", ("low",)),))):
            rejected = host.configure_catalog(1, (invalid,))
            assert rejected.code is NativeCatalogCode.REPLAY_CONFLICT
            assert rejected.generation == 1 and rejected.refused == "a"
            assert not rejected.keepalive_cleared and not rejected.transports_retired
        next_snapshot = host.configure_catalog(1, (facts("a", digest="d2", levels=("high", "low", "extra")), facts("c")))
        assert next_snapshot.code is NativeCatalogCode.OK
        assert (next_snapshot.generation, next_snapshot.before, next_snapshot.count, next_snapshot.added, next_snapshot.removed) == (2, 2, 2, ("c",), ("b",))
        assert next_snapshot.keepalive_cleared and next_snapshot.transports_retired
        empty = host.configure_catalog(2, ())
        assert empty.code is NativeCatalogCode.OK and empty.generation == 3
        assert empty.removed == ("a", "c")
    finally:
        host.close()


def test_generation_call_refresh_credit_and_failure_accounting(native_module):
    from pal.llm.native_model_service import GenerationCallAction, GenerationCallCode
    from pal.llm.native_retry import retry_input
    from pal.llm.native_usage import NativeUsageLedger
    from pal.llm.transport_contracts import LLMEndpointSpecStaleError

    host = NativeModelHost(native_module)
    try:
        ledger = NativeUsageLedger(host)
        assert host.configure_catalog(0, (facts("a"),)).code is NativeCatalogCode.OK
        opened = host.generation_call((0, 1, "a", False, True))
        assert opened.action is GenerationCallAction.ADMITTED and opened.identity
        stale = LLMEndpointSpecStaleError("fixture")
        retry = retry_input(stale, attempt=0, limit=1, accepted=False, semantic=False, fallback=lambda: "endpoint_spec_stale", entropy=0)
        receipt = host.generation_call((1, opened.identity, retry, True, None))
        assert receipt.action is GenerationCallAction.REFRESH
        assert host.generation_call((2, opened.identity, 1)).code is GenerationCallCode.STALE
        assert host.configure_catalog(1, (facts("a", digest="d2"),)).code is NativeCatalogCode.OK
        resumed = host.generation_call((2, opened.identity, 2))
        assert resumed.action is GenerationCallAction.ADMITTED and resumed.identity == opened.identity
        terminal = host.generation_call((1, opened.identity, retry, True, None))
        assert terminal.action is GenerationCallAction.FAILED
        assert host.generation_call((1, opened.identity, retry, True, None)).code is GenerationCallCode.INVALID
        assert ledger.snapshot()["failed_request_count"] == 1
        second = host.generation_call((0, 2, "a", False, True))
        accepted = retry_input(stale, attempt=0, limit=1, accepted=True, semantic=False, fallback=lambda: "endpoint_spec_stale", entropy=0)
        terminal = host.generation_call((1, second.identity, accepted, True, None))
        assert terminal.action is GenerationCallAction.FAILED and terminal.provider_started
        assert ledger.snapshot()["failed_request_count"] == 2
        assert host.generation_call((3, second.identity)).action is GenerationCallAction.RETIRED
    finally:
        host.close()


def test_catalog_issued_guard_and_retained_inputs_are_generation_bound(native_module):
    host, other = NativeModelHost(native_module), NativeModelHost(native_module)
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="hello"),),
                           (), GenerationPolicyIR(128))
    policy = ("openai_response", "a", "model", "origin", (("openai_response", "a", "model"),),
              (), ("low", "high"), False)
    generation_rules = (4096, 0, None, "low")
    budget_rules = (4096, 0, 1, 1, True)
    history = (False, False, False, False, False, False, False, True)
    row = (*facts("a"), policy, generation_rules, budget_rules, history)
    config = NativeEndpointConfig("a", "model", "http://127.0.0.1:1/v1", "openai_response", "fixture", direct=True)
    try:
        for owner in (host, other):
            assert owner.configure_catalog(0, (row,)).code is NativeCatalogCode.OK
        decision, guard = host.compile_catalog_admission("a", "d", 1, (128, 3, 0, 0, False, 0, 0),
            authorized_output_ceiling=None, persist=False, check_route=True, check_history=True)
        assert decision[:5] == (0, 128, 3, 0, 0) and decision[5] is not None and guard is not None
        assert host.measure_budget("a", "", "", request, replay_policy=guard).estimate > 0
        from dataclasses import replace
        from pal.llm.native_model_service import NativeHistoryAdmission
        forged = replace(guard, catalogue_history=False, history=NativeHistoryAdmission(True, True, True, True, True, True, True, True))
        with pytest.raises((TypeError, ValueError)):
            host.measure_budget("a", "", "", request, replay_policy=forged)
        with pytest.raises(NativeBudgetError) as cross:
            other.measure_budget("a", "", "", request, replay_policy=guard)
        assert cross.value.code is BudgetCode.STALE_CATALOG
        with pytest.raises(NativeBudgetError) as wrong:
            host.prepare_catalog_replay_guard("a", "wrong", 1, check_route=True)
        assert wrong.value.code is BudgetCode.STALE_CATALOG
        with pytest.raises(NativeBudgetError) as effort:
            host.prepare_catalog_replay_guard("a", "d", 1, check_route=True, effort_updates=True)
        assert effort.value.code is BudgetCode.INVALID
        with pytest.raises(NativeBudgetError) as unbound:
            host.measure_budget("a", "", "", request, limits=NativeCatalogueBudgetLimits(0, True, False))
        assert unbound.value.code is BudgetCode.INVALID
        oracle = host.measure_budget("a", "", "", request, replay_policy=guard,
            limits=NativeBudgetLimits(4096, 0, 128, 0, 1, 1, True, True, False), retain_generate=True)
        prepared = host.measure_budget("a", "", "", request, replay_policy=guard,
            limits=NativeCatalogueBudgetLimits(0, True, False), retain_generate=True)
        assert prepared.estimate == oracle.estimate
        assert (prepared.plan.physical, prepared.plan.target, prepared.plan.action) == (
            oracle.plan.physical, oracle.plan.target, oracle.plan.action)
        assert prepared.plan.physical == 3968
        assert prepared.generation_input is not None
        assert prepared.plan is not None and prepared.plan.terms is not None
        # Compound Portal preparation owns effective settings, budget and
        # optional compact attempt; retained response input is still detached.
        from pal.shared.tool_protocol import ToolDefinitionIR
        authored = replace(request, tools=(ToolDefinitionIR("fixture", "Fixture tool", {"type": "object"}),))
        attempts = []
        for candidate in (request, authored):
            # An unresolved wire surface cannot be consumed on the separate
            # legacy budget interface; only native compound preparation owns it.
            unresolved = host._budget_value("a", "", "", candidate, typed_surface=True, defer_policy=True)
            assert host._require().measure_budget(unresolved)[0] != BudgetCode.OK
            decision, admitted, raw = host.prepare_catalogue_request(
                "a", "d", 1, "", "", candidate, (128, 3, 0, 0, False, 0, 0),
                NativeCatalogueBudgetLimits(0, False, True), authorized_output_ceiling=64,
                persist=False, check_route=True, check_history=True, effort_updates=False,
                retain_usage=False, retain_generate=True,
                compact_preparation=NativeCompactPreparation(False, False, attempts.append))
            assert decision[:5] == (0, 64, 3, 0, 0) and admitted is not None and raw is not None
            effective = replace(candidate, policy=GenerationPolicyIR(64, thinking_level=ThinkingLevel.LOW))
            result = host.catalogue_budget_receipt("a", "", "", effective, raw, retain_usage=False, retain_generate=True)
            assert result.generation_input is not None and result.plan.physical == 4032
            assert host.finish_compact(attempts[-1], False) is False
        assert len(attempts) == 2 and attempts[0] != attempts[1]
        assert host.configure_catalog(1, ((*facts("a", digest="d2"), policy, generation_rules, (8192, 0, 100, 100, True), history),)).code is NativeCatalogCode.OK
        with pytest.raises(NativeBudgetError) as stale:
            host.measure_budget("a", "", "", request, replay_policy=guard)
        assert stale.value.code is BudgetCode.STALE_CATALOG
        with pytest.raises(NativeModelError) as generation:
            host.generate("a", request, "fixture", stream=False, timeout_ms=1000,
                          config=config, generation_input=prepared.generation_input)
        assert generation.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert generation.value.failure.diagnostic == "stale retained endpoint catalogue generation"
        with pytest.raises(NativeModelError) as count:
            host.open_retained_count(request, prepared.plan, config, timeout_ms=1000, poll=False, left=None,
                                     skip=0, preamble="", leading=(), active=None)
        assert count.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert count.value.failure.diagnostic == "stale retained endpoint catalogue generation"
        fresh = host.prepare_catalog_replay_guard("a", "d2", 2, check_route=True)
        fresh_budget = host.measure_budget("a", "", "", request, replay_policy=fresh,
            limits=NativeCatalogueBudgetLimits(0, False, False))
        assert fresh_budget.estimate > 0
        assert (fresh_budget.plan.physical, fresh_budget.plan.target) == (8064, 100)
    finally:
        host.close()
        other.close()


class Inventory:
    def __init__(self, values):
        self.values = values

    def list_enabled(self):
        return list(self.values)


def test_native_refresh_matches_portable_and_preserves_native_selection(native_module, tmp_path, monkeypatch):
    def forbidden(*args, **kwargs):
        pytest.fail("native catalogue refresh performed provider I/O or called the old Python effect path")

    legacy_path = prepare_database(tmp_path / "legacy.sqlite")
    native_path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    database = SqliteDatabase(legacy_path)
    try:
        native_settings = NativeRuntimeSettingsRepository(host, native_path)
        with database.bind_ctx([PalRuntimeSettingModel]), database.connection_context():
            legacy_settings = RuntimeSettingRepository()
            for settings in (legacy_settings, native_settings):
                settings.set_active_llm_endpoint_id("a")
            legacy_repo, native_repo = Inventory((endpoint("a"), endpoint("b"))), Inventory((endpoint("a"), endpoint("b")))
            native_invoker = ShapeEndpointInvoker(
                transport=DirectEndpointTransport(credential_resolver=forbidden),
                native_model_host=host, native_model_auto=True, native_model_required=True,
                native_projection_bridge=NativeProjectionBridge(host, direct=True))
            legacy_invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden))
            legacy = LLMRuntime(EndpointResolver(repository=legacy_repo), legacy_settings, endpoint_invoker=legacy_invoker,
                                config=RuntimeConfig(runtime_root=tmp_path))
            native = LLMRuntime(EndpointResolver(repository=native_repo), native_settings, endpoint_invoker=native_invoker,
                                config=RuntimeConfig(runtime_root=tmp_path))
            try:
                old_spec = native.active_endpoint()
                assert old_spec is not None
                old_digest = native._native_boundary_config_digest(old_spec)
                with monkeypatch.context() as guard:
                    guard.setattr(native_invoker, "refresh_credentials", forbidden)
                    guard.setattr(native_invoker, "prepare_endpoints", forbidden)
                    guard.setattr(native_invoker, "clear_keepalive", forbidden)
                    guard.setattr(host, "retain_endpoints", forbidden)
                    # Candidate changes without a replay handoff: add a new
                    # endpoint, change a non-replay property and remove b.
                    for repo in (legacy_repo, native_repo):
                        repo.values = (endpoint("a", max_output_tokens=2048), endpoint("c"))
                    left, right = legacy.refresh_llm_endpoints(), native.refresh_llm_endpoints()
                    for key in left.keys() - {"credentials_refreshed"}:
                        assert left[key] == right[key], key
                    assert right["credentials_refreshed"]
                    assert legacy.cache_profile_generation == native.cache_profile_generation == 2
                    with pytest.raises(NativeBudgetError) as stale_route:
                        host.select_catalogue_route(1, "a", requires_vision=False)
                    assert stale_route.value.code is BudgetCode.STALE_CATALOG
                    assert host.select_catalogue_route(2, "b", requires_vision=False) is None
                    assert host.select_catalogue_route(2, "c", requires_vision=True) == "c"
                    assert native.snapshot_turn_settings().thinking_levels == legacy.snapshot_turn_settings().thinking_levels
                    with pytest.raises(NativeBudgetError) as stale_policy:
                        host.compile_catalog_policy("a", old_digest, 1, (4096, 3, 0, 0, False, 0, 0),
                                                    authorized_output_ceiling=None, persist=False)
                    assert stale_policy.value.code is BudgetCode.STALE_CATALOG
                    current = native.active_endpoint()
                    request = LLMRequestIR((), (), GenerationPolicyIR(4096))
                    assert native._compile_generation_policy(current, request.policy, request, check_replay=False).max_output_tokens == 2048
                    for repo in (legacy_repo, native_repo):
                        repo.values = (endpoint("a", model="different-model"), endpoint("c"))
                    for runtime in (legacy, native):
                        with pytest.raises(ValueError, match="Replay-affecting"):
                            runtime.refresh_llm_endpoints()
                        assert runtime.cache_profile_generation == 2
                        assert runtime.active_endpoint().model_id != "different-model"
                    from pal.llm.cache_policy import CacheProfileError
                    native_repo.values = (endpoint("a", capabilities_blob={"future_provider_extension": True}), endpoint("c"))
                    with pytest.raises(CacheProfileError, match="unsupported native endpoint capability"):
                        native.refresh_llm_endpoints()
                    assert native.cache_profile_generation == 2
                    assert native.active_endpoint().max_output_tokens == 2048
                # The selected native generation must match the admitted
                # catalogue, including the newly added endpoint.
                native.apply_model_selection("c", "high")
                assert native.active_endpoint_id == "c"
                assert host.select_catalogue_route(2, None, requires_vision=False) == "c"
            finally:
                legacy.close()
                native.close()
    finally:
        host.close()


@pytest.mark.parametrize("shape,provider,url", [
    ("openai_response", "openai", "https://api.openai.com/v1"),
    ("openai_completion", "openai", "https://api.openai.com/v1"),
    ("anthropic_messages", "anthropic", "https://api.anthropic.com"),
    ("gemini_interactions", "google", "https://generativelanguage.googleapis.com/v1beta"),
])
def test_catalog_policy_matches_portable_runtime(native_module, tmp_path, monkeypatch, shape, provider, url):
    from dataclasses import replace

    def forbidden(*args, **kwargs):
        pytest.fail("catalogue request policy entered a former Python policy or provider path")

    legacy_path = prepare_database(tmp_path / "legacy.sqlite")
    native_path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    database = SqliteDatabase(legacy_path)
    try:
        native_settings = NativeRuntimeSettingsRepository(host, native_path)
        with database.bind_ctx([PalRuntimeSettingModel]), database.connection_context():
            legacy_settings = RuntimeSettingRepository()
            for settings in (legacy_settings, native_settings):
                settings.set_active_llm_endpoint_id("a")
            capability = {"prompt_cache": {"enabled": False}}
            if shape == "openai_response":
                capability["reasoning_context"] = "current_turn"
            source = endpoint("a", model="fixture-model", wire_shape=shape, provider=provider, base_url=url,
                              capabilities_blob=capability, max_output_tokens=4096)
            native_invoker = ShapeEndpointInvoker(
                transport=DirectEndpointTransport(credential_resolver=forbidden),
                native_model_host=host, native_model_auto=True, native_model_required=True,
                native_projection_bridge=NativeProjectionBridge(host, direct=True))
            legacy = LLMRuntime(EndpointResolver(endpoints=(source,)), legacy_settings,
                                endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden)),
                                config=RuntimeConfig(runtime_root=tmp_path))
            native = LLMRuntime(EndpointResolver(endpoints=(source,)), native_settings, endpoint_invoker=native_invoker,
                                config=RuntimeConfig(runtime_root=tmp_path))
            monkeypatch.setattr(native_invoker, "native_model_route", forbidden)
            spec = LLMEndpointSpec.from_value(source)
            base = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="hello"),),
                                (), GenerationPolicyIR(8000))
            try:
                cases = [
                    (base.policy, {}, None),
                    (base.policy, {"think_levels": {"a": "high"}}, None),
                    (base.policy, {"think_levels": {"a": "off"}}, None),
                    (base.policy, {"think_levels": {"a": None}}, None),
                    (replace(base.policy, thinking_selection="lowest_supported"), {}, None),
                    (replace(base.policy, thinking_level=ThinkingLevel.HIGH), {}, 6000),
                    (replace(base.policy, thinking_level=ThinkingLevel.MAX), {}, None),
                    (replace(base.policy, thinking_budget_tokens=1500), {}, None),
                    (replace(base.policy, thinking_budget_tokens=4096), {}, None),
                    (replace(base.policy, reasoning_context="all_turns"), {}, None),
                ]
                with monkeypatch.context() as fence:
                    fence.setattr(native, "_compile_native_generation_policy", forbidden)
                    fence.setattr(native, "_effective_thinking_level", forbidden)
                    fence.setattr(native, "_thinking_levels", forbidden)
                    for persist in (False, True):
                        for policy, metadata, override in cases:
                            for settings in (legacy_settings, native_settings):
                                settings.set_think_level("a", "invalid")
                            request = replace(base, policy=policy, metadata=metadata)
                            try:
                                expected = legacy._compile_generation_policy(spec, policy, request, check_replay=persist,
                                                                               authorized_output_ceiling=override)
                            except LLMRequestPreparationError as exc:
                                with pytest.raises(LLMRequestPreparationError) as refused:
                                    native._compile_generation_policy(spec, policy, request, check_replay=persist,
                                                                      authorized_output_ceiling=override)
                                assert str(exc) == str(refused.value)
                            else:
                                actual = native._compile_generation_policy(spec, policy, request, check_replay=persist,
                                                                           authorized_output_ceiling=override)
                                assert actual == expected
                                assert actual.native_policy_pin is not None
                            assert native_settings.get_think_level("a") == legacy_settings.get_think_level("a")
                with native_settings.selection_transaction():
                    native_settings.set_think_level("a", "high")
                    actual = native._compile_generation_policy(spec, base.policy, base, check_replay=True)
                    assert actual.thinking_level is ThinkingLevel.HIGH
                assert native_settings.get_think_level("a") == "high"
            finally:
                legacy.close()
                native.close()
    finally:
        host.close()


@pytest.mark.parametrize("with_pending,refresh_at,projected,force_pending_count,refuse_at", [
    (pending, refresh, projected, False, None) for pending in (False, True)
    for refresh, projected in ((None, False), (None, True), ("description", False), ("successor", False), ("final", False))
] + [(True, None, False, True, None), (False, None, False, False, "source"),
     (True, None, False, True, "pending"), (False, None, False, False, "successor"),
     (False, "cancel_count", False, False, None), (False, "cancel_submit", False, False, None)])
def test_catalogue_compact_preparation_matches_portable(native_module, tmp_path, monkeypatch, with_pending, refresh_at, projected, force_pending_count, refuse_at):
    import asyncio
    import json
    import threading
    from dataclasses import replace
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from pal.llm.ir import PromptRegionIR
    from pal.shared.json_values import thaw_json
    from tests.test_model_compaction_strategies import OperationTransport, native_output
    from tests.test_model_switch import Settings

    seen = []
    def count_value(prior_counts, compact_seen):
        phase = "successor" if compact_seen else "pending" if prior_counts else "source"
        return 100_000_000 if phase == refuse_at else 41
    class Provider(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            value = ({"output": native_output(), "usage": {"input_tokens": 80, "output_tokens": 41}}
                     if self.path.endswith("/compact") else {"object": "response.input_tokens", "input_tokens":
                        count_value(sum(path.endswith("/input_tokens") for path, _ in seen[:-1]),
                                    any(path.endswith("/compact") for path, _ in seen[:-1]))})
            body = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Provider)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    monkeypatch.setenv("SHARED_TEST_KEY", "synthetic-fixture")

    def forbidden(*args, **kwargs):
        pytest.fail("strict compact used a former preparation or provider path")

    mount = host.prepare_endpoint_plan
    monkeypatch.setattr(host, "prepare_endpoint_plan", lambda config: mount(
        replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
    source = endpoint("a", model="gpt-6.2-sol", transport="http",
                      capabilities_blob={"prompt_cache": {"enabled": False}, "compaction_strategy": "openai_responses",
                                         "strategy_options": {"count_input": True}},
                      **({"context_window": 8192} if force_pending_count else {}))
    settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
    settings.set_active_llm_endpoint_id("a")
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=forbidden), native_model_host=host,
        native_model_auto=True, native_model_required=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    native = LLMRuntime(EndpointResolver(endpoints=(source,)), settings, endpoint_invoker=invoker,
                        config=RuntimeConfig(runtime_root=tmp_path))
    class PortableCounts(OperationTransport):
        def frames(self, endpoint, request):
            if request.operation == "input_tokens":
                self.count = count_value(sum(r.operation == "input_tokens" for r in self.requests),
                                         any(r.operation == "compact" for r in self.requests))
            yield from super().frames(endpoint, request)
    portable = PortableCounts()
    oracle = LLMRuntime(EndpointResolver(endpoints=(source,)), Settings("a"),
                        endpoint_invoker=ShapeEndpointInvoker(transport=portable))
    prompt = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("fixed"),), message_id="system", prompt_region=PromptRegionIR.STABLE_SYSTEM)
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("remember 47"),), message_id="u", prompt_region=PromptRegionIR.SETTLED_HISTORY)
    answer = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("noted"),), message_id="a", prompt_region=PromptRegionIR.SETTLED_HISTORY)
    request = LLMRequestIR((prompt, user, answer), (), GenerationPolicyIR(128), logical_scope_id="compact")
    pending = replace(request, messages=(prompt, LLMMessageIR(MessageRole.USER, (TextPartIR("next " * 10000 if force_pending_count else "next"),), message_id="next")),
                      logical_scope_id="compact-next", policy=GenerationPolicyIR(256)) if with_pending else None
    try:
        if refuse_at is None:
            expected = asyncio.run(oracle.acompact_native(request, next_request=pending))
        else:
            with pytest.raises(LLMRequestPreparationError) as oracle_refused:
                asyncio.run(oracle.acompact_native(request, next_request=pending))
        if projected:
            from pal.llm.ir import NativeHistoryProjection, NativeProjectedMessages
            from pal.memory.native_turn_storage import native_turn_table_factory
            from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
            store = L1TurnStore((L1TurnIR("compact-turn", (user, answer), L1TurnState.SETTLED),),
                               table_factory=native_turn_table_factory(native_module))
            selected = store.select_native_history("")
            assert selected is not None
            view = NativeProjectedMessages((prompt,), selected.batches, (), forbidden)
            request = replace(request, messages=view,
                              native_history_projection=NativeHistoryProjection(1, selected.batches, view))
        monkeypatch.setattr(host, "compile_catalog_admission", forbidden)
        monkeypatch.setattr(host, "measure_budget", forbidden)
        monkeypatch.setattr(invoker, "native_model_route", forbidden)
        monkeypatch.setattr(invoker, "encode_request", forbidden)
        monkeypatch.setattr(invoker, "invoke_operation", forbidden)
        monkeypatch.setattr(native, "_compact_successor_context", forbidden)
        from pal.llm.native_model_service import (NativeAuxKind, NativeStreamReceipt, NativeCompactFinished,
                                                  NativeCompactNeedPending, NativeCompactSubmitReady, NativeCompactAdmissionError)
        raw_advance = host.advance_compact_program
        raw_complete = host.finalize_catalogue_compact
        effects, joined, completions = [], [], []
        from pal.llm.transport_contracts import LLMStreamControl
        control = LLMStreamControl()
        carriers = {}
        refreshed = False
        def advance(attempt, measured=None, **kwargs):
            nonlocal refreshed
            last = joined[-1][0] if joined else None
            if not refreshed and (
                refresh_at == "description" and ((with_pending and measured is not None and not kwargs.get("start")) or
                                                  (not with_pending and last == "count")) or
                refresh_at == "successor" and last == "submit" or
                refresh_at == "final" and last == "successor"
            ):
                native.refresh_llm_endpoints()
                refreshed = True
            result = raw_advance(attempt, measured, **kwargs)
            if isinstance(result, NativeStreamReceipt):
                kind = "submit" if kwargs.get("submit") else "successor" if last == "submit" else "count"
                carriers[result.stream_id] = (kind, attempt)
                effects.append(kind)
                if refresh_at == f"cancel_{kind}":
                    control.cancel("fixture cancellation")
            elif isinstance(result, NativeCompactNeedPending):
                effects.append("pending")
            elif isinstance(result, NativeCompactSubmitReady):
                effects.append("ready")
            elif isinstance(result, NativeCompactFinished):
                completions.append(attempt)
            return result
        monkeypatch.setattr(host, "advance_compact_program", advance)
        for name in ("open_owned_successor", "prepare_auxiliary", "describe_compact_pair", "finalize_catalogue_compact", "complete_compact_replay"):
            monkeypatch.setattr(host, name, forbidden)
        auxiliary = invoker.native_auxiliary_program
        def observed_auxiliary(*args, **kwargs):
            assert kwargs["kind"] is NativeAuxKind.COMPACT and kwargs["opening"] is not None
            return auxiliary(*args, **kwargs)
        monkeypatch.setattr(invoker, "native_auxiliary_program", observed_auxiliary)
        close = host.close_stream
        def close_checked(stream):
            if stream in carriers:
                kind, attempt = carriers.pop(stream)
                with pytest.raises(NativeModelError):
                    raw_advance(attempt, poll=True)
                with pytest.raises(RuntimeError, match="could not settle"):
                    host.finish_compact(attempt, True)
                if kind == "successor":
                    with pytest.raises(NativeCompactAdmissionError, match="out-of-order"):
                        raw_complete(attempt)
                close(stream)
                if kind == "successor":
                    with pytest.raises(NativeCompactAdmissionError, match="out-of-order"):
                        raw_complete(attempt)
                joined.append((kind, attempt))
            else:
                close(stream)
        monkeypatch.setattr(host, "close_stream", close_checked)
        if refresh_at in {"cancel_count", "cancel_submit"}:
            from pal.llm.transport_contracts import LLMStreamCancelledError
            with pytest.raises(LLMStreamCancelledError):
                asyncio.run(native.acompact_native(request, next_request=pending, stream_control=control))
            assert not completions and not carriers and joined
            assert joined[-1][0] == refresh_at.removeprefix("cancel_")
            with pytest.raises(NativeModelError):
                raw_advance(joined[-1][1], poll=True)
            assert sum(path.endswith("/compact") for path, _ in seen) <= (1 if refresh_at == "cancel_submit" else 0)
            return
        if refresh_at == "description":
            from pal.llm.native_model_service import SubmissionExtent
            with pytest.raises(NativeModelError) as refused:
                asyncio.run(native.acompact_native(request, next_request=pending))
            assert refused.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
            assert refreshed and not completions
            assert not any(path.endswith("/compact") for path, _ in seen)
            return
        if refresh_at == "successor":
            from pal.llm.transport_contracts import LLMEndpointSpecStaleError
            with pytest.raises(LLMEndpointSpecStaleError):
                asyncio.run(native.acompact_native(request, next_request=pending))
            assert refreshed and not completions
            assert sum(path.endswith("/compact") for path, _ in seen) == 1
            assert not seen[-1][0].endswith("/input_tokens"), "no stale successor submitted"
            return
        if refresh_at == "final":
            with pytest.raises(LLMRequestPreparationError, match="adapter changed"):
                asyncio.run(native.acompact_native(request, next_request=pending))
            assert refreshed and not completions
            assert sum(path.endswith("/compact") for path, _ in seen) == 1
            return
        if refuse_at is not None:
            with pytest.raises(LLMRequestPreparationError) as native_refused:
                asyncio.run(native.acompact_native(request, next_request=pending))
            assert str(native_refused.value) == str(oracle_refused.value)
            assert not completions
            assert seen == [(f"/v1/responses/{r.operation}", thaw_json(r.payload)) for r in portable.requests]
            return
        actual = asyncio.run(native.acompact_native(request, next_request=pending))
        assert len(completions) == 1 and all(attempt == completions[0] for _, attempt in joined)
        assert effects == ["count", *(["pending"] if with_pending else []), *(["count"] if force_pending_count else []), "ready", "submit", "successor"]
        assert [kind for kind, _ in joined] == ["count", *(["count"] if force_pending_count else []), "submit", "successor"]
        assert actual[1:] == expected[1:]
        actual_payload, expected_payload = thaw_json(actual[0].payload), thaw_json(expected[0].payload)
        # Adapter identity binds each independent implementation to its own
        # revision; all replay content and the semantic marker must match.
        assert actual_payload["_pal_compaction"].pop("adapter") == native.model_adapters["a"].identity
        assert expected_payload["_pal_compaction"].pop("adapter") == oracle.model_adapters["a"].identity
        assert actual_payload == expected_payload
        assert seen == [(f"/v1/responses/{r.operation}", thaw_json(r.payload)) for r in portable.requests]
        if projected:
            assert not view.materialized and not selected.records[0].materialized
    finally:
        native.close()
        oracle.close()
        server.shutdown()
        server.server_close()
        worker.join(2)


def test_catalogue_generation_compact_verdict_is_native(native_module, tmp_path, monkeypatch):
    import asyncio
    from pal.llm.contracts import LLMPreflightRequest, collect_generation
    from pal.llm.ir import LLMFinishReason
    from tests.test_model_switch import Settings

    def forbidden(*args, **kwargs):
        pytest.fail("native generation recomputed its compact verdict or submitted provider bytes")

    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
    settings.set_active_llm_endpoint_id("a")
    source = endpoint("a", model="fixture-model", wire_shape="openai_completion",
                      context_window=128, max_output_tokens=128, supports_streaming=False)
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=forbidden), native_model_host=host,
        native_model_auto=True, native_model_required=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    native = LLMRuntime(EndpointResolver(endpoints=(source,)), settings, endpoint_invoker=invoker,
                        config=RuntimeConfig(runtime_root=tmp_path))
    oracle = LLMRuntime(EndpointResolver(endpoints=(source,)), Settings("a"),
                        endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden)))
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("bounded input " * 400),), message_id="u"),),
                           (), GenerationPolicyIR(128))
    try:
        prepared = native._compile_request(source, request)
        assert prepared.native_budget_advice is not None
        assert prepared.native_budget_advice.compact_required
        assert prepared.native_budget_advice.reserved_output == 128
        expected = oracle._generate_response(request)
        assert expected.response.finish_reason is LLMFinishReason.COMPACT_REQUIRED
        monkeypatch.setattr(native, "_target_input_budget", forbidden)
        for actual in (native._generate_response(request), asyncio.run(collect_generation(native.generate(request)))):
            assert actual.response.finish_reason is expected.response.finish_reason
            assert actual.target_input_budget == expected.target_input_budget
            assert actual.reserved_output_tokens == expected.reserved_output_tokens
        left = oracle._preflight_response(LLMPreflightRequest(request))
        right = native._preflight_response(LLMPreflightRequest(request))
        assert (right.status, right.target_input_budget, right.reserved_output_tokens) == (
            left.status, left.target_input_budget, left.reserved_output_tokens)
    finally:
        native.close()
        oracle.close()


@pytest.mark.parametrize("shape,provider,omit_usage,async_generation,early_reject,stale_catalog,missing_attempt,call_fault", [
    (shape, provider, omit, asynchronous, False, False, False, None)
    for shape, provider in (("openai_response", "openai"), ("openai_completion", "openai"),
                            ("anthropic_messages", "anthropic"), ("gemini_interactions", "google"))
    for omit in (False, True) for asynchronous in (False, True)
] + [("openai_response", "openai", False, True, True, False, False, None),
     ("openai_response", "openai", False, True, False, True, False, None),
     ("openai_response", "openai", False, True, False, False, True, None)] +
    [("openai_response", "openai", False, asynchronous, False, False, False, fault)
     for asynchronous in (False, True) for fault in ("refresh", "refresh_twice", "wrong_call", "post_stale", "premature_settle")])
def test_catalogue_terminal_usage_matches_portable(native_module, tmp_path, monkeypatch, shape, provider, omit_usage, async_generation, early_reject, stale_catalog, missing_attempt, call_fault):
    from dataclasses import replace
    from pal.llm.ir import LLMFinishReason, WireShape
    from tests.test_model_switch import Settings
    from tests.test_native_vision_projection import LocalImageProvider

    fixture = LocalImageProvider(WireShape(shape), omit_usage=omit_usage)
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    monkeypatch.setenv("SHARED_TEST_KEY", "synthetic-fixture")
    settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
    settings.set_active_llm_endpoint_id("a")
    source = endpoint("a", model="vision", wire_shape=shape, provider=provider, transport="http",
                      base_url=fixture.url, supports_streaming=False)

    def forbidden(*args, **kwargs):
        pytest.fail("native catalogue entered the former Python usage publication path")

    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=forbidden), native_model_host=host,
        native_model_auto=True, native_model_required=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    native = LLMRuntime(EndpointResolver(endpoints=(source,)), settings, endpoint_invoker=invoker,
                        config=RuntimeConfig(runtime_root=tmp_path))
    oracle = LLMRuntime(EndpointResolver(endpoints=(source,)), Settings("a"),
                        endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "fixture")))
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="u"),),
                           (), GenerationPolicyIR(128), logical_scope_id="usage")
    try:
        import asyncio
        from pal.llm.contracts import collect_generation
        from pal.llm.native_model_service import NativeGenerationSettled, GenerationCallAction, GenerationCallCode
        from pal.llm.transport_contracts import LLMEndpointSpecStaleError
        monkeypatch.setattr(host, "remember_budget", forbidden)
        assert not hasattr(host._require(), "remember_terminal_usage")
        from pal.llm.native_usage import NativeUsageLedger
        assert isinstance(native.usage_ledger, NativeUsageLedger)
        monkeypatch.setattr(native, "_remember_usage", forbidden)
        monkeypatch.setattr(native, "_record_success", forbidden)
        monkeypatch.setattr(native.usage_ledger, "record_success", forbidden)
        monkeypatch.setattr(native.usage_ledger, "record_failed_request", forbidden)
        real_call = host.generation_call
        receipts = []
        def observe_call(command):
            receipt = real_call(command)
            receipts.append(receipt)
            return receipt
        monkeypatch.setattr(host, "generation_call", observe_call)
        real_updates = invoker.native_update_program
        starts = []
        if call_fault in ("refresh", "refresh_twice"):
            def stale_updates(*args, **kwargs):
                starts.append(1)
                if len(starts) == 1 or call_fault == "refresh_twice":
                    raise LLMEndpointSpecStaleError("fixture before provider submission")
                return real_updates(*args, **kwargs)
            monkeypatch.setattr(invoker, "native_update_program", stale_updates)
        budget = host.catalogue_budget_receipt
        def observe_budget(*args, **kwargs):
            receipt = budget(*args, **kwargs)
            assert receipt.usage_prefix is None
            return receipt
        monkeypatch.setattr(host, "catalogue_budget_receipt", observe_budget)
        monkeypatch.setattr(invoker, "native_model_route", forbidden)
        monkeypatch.setattr(host, "start_recovery_program", forbidden)
        monkeypatch.setattr(native, "_recover_length_program", forbidden)
        settlements = []
        finish = host.finish_catalogue_generation
        def settle(first, intent, **kwargs):
            assert first.native_generation_terminal is not None
            if stale_catalog:
                native.refresh_llm_endpoints()
            # The observer cannot substitute quantities or an attempt identity
            # for the joined native terminal's actual semantic facts.
            altered = replace(first, usage=replace(first.usage, input_tokens=99999), attempt_ids=("not-the-joined-id",))
            if call_fault == "post_stale":
                raise LLMEndpointSpecStaleError("fixture after physical join")
            if call_fault == "wrong_call":
                other = real_call((0, native.cache_profile_generation, "a", False, True))
                assert other.action is GenerationCallAction.ADMITTED
                try:
                    with pytest.raises(NativeModelError) as refused:
                        finish(altered, intent, **{**kwargs, "generation_call": other.identity})
                    assert "logical generation call changed" in refused.value.failure.diagnostic
                    raise refused.value
                finally:
                    assert real_call((3, other.identity)).action is GenerationCallAction.RETIRED
            result = finish(altered, intent, **kwargs)
            assert isinstance(result, NativeGenerationSettled) and result.accepted
            settlements.append(result.usage)
            with pytest.raises((TypeError, RuntimeError)):
                finish(first, intent, **kwargs)
            return result
        monkeypatch.setattr(host, "finish_catalogue_generation", settle)
        left = oracle._generate_response(request)
        rejected = []
        if early_reject or call_fault == "premature_settle":
            from pal.llm.native_model_service import NativeComplete
            from pal.llm.native_retry import retry_input
            from pal.llm.output_recovery import recovery_intent
            take = host.take_poll
            def early(stream, ticket):
                value, error = take(stream, ticket)
                if isinstance(value, NativeComplete) and value.response.native_generation_terminal is not None:
                    identity = next(r.identity for r in receipts if r.action is GenerationCallAction.ADMITTED)
                    facts = retry_input(RuntimeError("fixture before join"), attempt=0, limit=1, accepted=True,
                                        semantic=True, fallback=lambda: "provider_started", entropy=0)
                    assert real_call((1, identity, facts, True, None)).code is GenerationCallCode.BUSY
                    assert real_call((3, identity)).code is GenerationCallCode.BUSY
                    assert native.usage_ledger.snapshot()["request_count"] == 0
                    if early_reject:
                        first = replace(value.response, attempt_ids=("early",))
                        with pytest.raises(NativeModelError) as refused:
                            finish(first, recovery_intent(request, None), allow_discarded_retry=False)
                        assert "joined generation terminal" in refused.value.failure.diagnostic
                    rejected.append(stream)
                return value, error
            monkeypatch.setattr(host, "take_poll", early)
        if early_reject:
            before = len(fixture.requests)
            failed = asyncio.run(collect_generation(native.generate(request)))
            assert failed.response.finish_reason is LLMFinishReason.ERROR
            assert failed.response.native_generation_terminal is None
            assert len(rejected) == 1 and not settlements
            assert len(fixture.requests) == before + 1
            return
        if missing_attempt:
            invoker.configure_attempt_sink(lambda _attempt: True)
            before = len(fixture.requests)
            failed = asyncio.run(collect_generation(native.generate(request)))
            assert failed.response.finish_reason is LLMFinishReason.ERROR
            assert len(fixture.requests) == before + 1
            assert native.usage_ledger.snapshot()["successful_request_count"] == 0
            assert not settlements
            return
        before = len(fixture.requests)
        right = asyncio.run(collect_generation(native.generate(request))) if async_generation else native._generate_response(request)
        if call_fault in ("refresh_twice", "wrong_call", "post_stale"):
            assert right.response.finish_reason is LLMFinishReason.ERROR
            assert len(fixture.requests) == before + (0 if call_fault == "refresh_twice" else 1)
            assert native.usage_ledger.snapshot()["successful_request_count"] == 0
            assert native.usage_ledger.snapshot()["failed_request_count"] == 1
            assert native.usage_ledger.snapshot()["failed_attempt_count"] == 0
            assert native.usage_ledger.snapshot()["provider_request_count"] == (0 if call_fault == "refresh_twice" else 1)
            assert sum(r.action is GenerationCallAction.REFRESH for r in receipts) == (1 if call_fault == "refresh_twice" else 0)
            assert sum(r.action is GenerationCallAction.FAILED for r in receipts) == 1
            return
        if call_fault == "premature_settle":
            assert len(rejected) == 1
        if call_fault == "refresh":
            assert starts == [1, 1]
            assert len(fixture.requests) == before + 1
            assert sum(r.action is GenerationCallAction.REFRESH for r in receipts) == 1
            assert len({r.identity for r in receipts if r.action is GenerationCallAction.ADMITTED}) == 1
        assert left.response.finish_reason is right.response.finish_reason is LLMFinishReason.STOP
        assert len(settlements) == 1 and right.response.native_generation_terminal is None
        assert settlements[0].published is (not omit_usage and not stale_catalog)
        assert settlements[0].code is (BudgetCode.STALE_CATALOG if stale_catalog else BudgetCode.OK)
        expected_tokens = 0 if omit_usage else 13
        assert right.response.usage.input_tokens + right.response.usage.output_tokens == expected_tokens
        for key in ("request_count", "successful_request_count", "failed_request_count", "provider_request_count",
                    "provider_response_count", "failed_attempt_count", "usage_reported_request_count", "latest_provider_response_count",
                    "input_tokens", "output_tokens", "latest_input_tokens", "latest_output_tokens"):
            assert native.usage_ledger.snapshot()[key] == oracle.usage_ledger.snapshot()[key], key
        next_user = LLMMessageIR(MessageRole.USER, (TextPartIR("next"),), message_id="next")
        for runtime, first in ((oracle, left), (native, right)):
            follow = replace(request, messages=(*request.messages, first.response.message, next_user))
            prepared = runtime._compile_request(source, follow, count_native=False)
            skipped = omit_usage or (runtime is native and stale_catalog)
            assert prepared.budget_details["budget_source"] == ("local" if skipped else "usage_delta")
            assert prepared.budget_details["baseline_tokens"] == (0 if skipped else expected_tokens)
    finally:
        native.close()
        oracle.close()
        fixture.close()


@pytest.mark.parametrize("count_mode", ["local_over", "provider_fits", "provider_over", "provider_unobserved"])
def test_native_generation_budget_seal_rejects_unadmitted_retained_seed(native_module, count_mode):
    """A caller cannot cross the budget gate even with an authentic native seed."""
    from dataclasses import replace
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    import json
    import threading
    from pal.llm.native_model_service import GenerationCallCode, NativeBudgetCounted, NativeComplete, NativeFailure

    sent = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            sent.append(self.path)
            if self.path.endswith("/input_tokens"):
                value = {"input_tokens": 9000 if count_mode == "provider_over" else 1}
            else:
                value = {"id": "fixture", "model": "model", "status": "completed",
                         "output": [{"type": "message", "role": "assistant",
                                     "content": [{"type": "output_text", "text": "ok"}]}],
                         "usage": {"input_tokens": 41, "output_tokens": 1}}
            data = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    host = NativeModelHost(native_module)
    config = NativeEndpointConfig("a", "model", f"http://127.0.0.1:{server.server_port}/v1",
                                  "openai_response", "fixture", options={"count_input": True}, direct=True)
    local = count_mode == "local_over"
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER,
                           (TextPartIR("bounded input " * 4000 if local else "hello"),), message_id="u"),),
                           (), GenerationPolicyIR(128))
    policy = ("openai_response", "a", "model", "origin", (("openai_response", "a", "model"),),
              (), ("low", "high"), False)
    row = (*facts("a"), policy, (4096, 0, None, "low"), (4096, 0, 1, 1, True),
           (False, False, False, False, False, False, False, True))
    try:
        assert host.configure_catalog(0, (row,)).code is NativeCatalogCode.OK
        call = host.generation_call((0, 1, "a", False, True))
        assert call.code is GenerationCallCode.OK
        decision, guard, raw = host.prepare_catalogue_request(
            "a", "d", 1, "", "", request, (128, 3, 0, 0, False, 0, 0),
            NativeCatalogueBudgetLimits(0, not local, False), authorized_output_ceiling=None,
            persist=False, check_route=True, check_history=True, effort_updates=False,
            retain_usage=False, retain_generate=True, compact_preparation=None, generation_call=call.identity)
        assert guard is not None and raw is not None
        effective = replace(request, policy=GenerationPolicyIR(128, thinking_level=ThinkingLevel.LOW))
        budget = host.catalogue_budget_receipt("a", "", "", effective, raw, retain_usage=False, retain_generate=True)
        assert budget.generation_input is not None and budget.plan is not None

        def submit():
            return host.generate("a", effective, "fixture", stream=False, timeout_ms=3000,
                                 config=config, generation_input=budget.generation_input,
                                 retain_recovery_binding=True)

        def refuses():
            with pytest.raises(NativeModelError) as failure:
                unexpected = submit()
                host.close_stream(unexpected.stream_id)
            assert failure.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
            assert failure.value.failure.diagnostic == "native generation call admission changed"

        if not local:
            assert budget.plan.terms is not None
        refuses()
        assert not sent
        if local:
            assert budget.plan.advice is not None and budget.plan.advice.compact_required
        else:
            opened = host.open_retained_count(effective, budget.plan, config, timeout_ms=3000, poll=False,
                                              left=None, skip=0, preamble="", leading=(), active=None)
            assert not isinstance(opened, NativeBudgetCounted)
            assert host.generation_call((3, call.identity)).code is GenerationCallCode.BUSY
            refuses()
            if count_mode != "provider_unobserved":
                for _ in range(20):
                    counted = host.next(opened.stream_id)
                    if isinstance(counted, NativeBudgetCounted):
                        break
                assert isinstance(counted, NativeBudgetCounted)
                assert counted.advice is not None
                assert counted.advice.compact_required == (count_mode == "provider_over")
                refuses()  # A result is not a physical join.
            host.close_stream(opened.stream_id)
            if count_mode == "provider_fits":
                generation = submit()
                try:
                    for _ in range(20):
                        result = host.next(generation.stream_id)
                        if isinstance(result, (NativeComplete, NativeFailure)):
                            break
                    assert isinstance(result, NativeComplete)
                finally:
                    host.close_stream(generation.stream_id)
                pin = result.response.native_generation_terminal
                assert pin is not None
                pin.release()
                assert sent == ["/v1/responses/input_tokens", "/v1/responses"]
            else:
                refuses()
                assert all(path.endswith("/input_tokens") for path in sent)
        assert host.generation_call((3, call.identity)).code is GenerationCallCode.OK
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        worker.join(2)
