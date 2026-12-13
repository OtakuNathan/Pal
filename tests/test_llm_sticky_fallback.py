from __future__ import annotations
from contextlib import contextmanager
from pal.llm.portable_settings import PortableSettingsSnapshots
from pal.llm.contracts import collect_generation
from tests.core_factory import build_core

import asyncio
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

from tests.legacy_host.runtime import PalCore
from pal.execution import CapabilityCall, register_with_core as register_execution_with_core
from pal.llm import EndpointResolver, LLMRuntime, RuntimeSettingRepository
from pal.llm.repository import LLM_ENDPOINT_FALLBACK_SETTING_KEY
from pal.llm.contracts import generation_result_from_values, request_ir_from_prompt
from pal.llm.capabilities import LLMIntrospectionProvider
from tests.legacy_host.llm_registration import register_with_core as register_llm_with_core
from tests.legacy_host.runtime_app import open_runtime
from pal.shared import LLMFinishReason


class _FailoverInvoker:
    def __init__(self) -> None:
        self.calls: list[str] = []

    def invoke(self, endpoint, request, **kwargs):
        _ = kwargs
        self.calls.append(endpoint.endpoint_id)
        if endpoint.endpoint_id == "broken":
            raise RuntimeError("broken endpoint")
        return generation_result_from_values(text=f"ok:{endpoint.endpoint_id}").response, ()

    def invoke_stream(self, endpoint, request):
        raise NotImplementedError


def _fake_endpoint(endpoint_id: str, model_id: str):
    return SimpleNamespace(
        endpoint_id=endpoint_id,
        model_id=model_id,
        provider="openai",
        display_name=model_id,
        wire_shape="openai_completion",
        transport="http",
        base_url="https://example.test/v1",
        auth_kind="api_key_ref",
        credential_ref=f"{endpoint_id.upper()}_API_KEY",
        capabilities_blob={},
        thinking_levels_blob=["off"],
        default_thinking_level="off",
        supports_tools=True,
        supports_streaming=False,
        supports_vision=False,
        max_output_tokens=1024,
        context_window=8192,
        input_modalities_blob=[],
        output_modalities_blob=[],
        priority=0,
        enabled=True,
        notes=None,
    )


class _MemorySettingsRepository(PortableSettingsSnapshots):
    def __init__(self, active: str | None = None) -> None:
        self.think_levels: dict[str, str] = {}
        self.active_endpoint_id: str | None = active

    def get(self, setting_key):
        return None

    def set(self, setting_key, setting_value):
        return setting_value

    @contextmanager
    def selection_transaction(self):
        yield

    def get_think_level(self, endpoint_id: str) -> str | None:
        return self.think_levels.get(endpoint_id)

    def set_think_level(self, endpoint_id: str, think_level: str) -> None:
        self.think_levels[endpoint_id] = str(think_level)

    def get_legacy_think_level(self) -> str | None:
        return None

    def delete_legacy_think_level(self) -> bool:
        return False

    def get_active_llm_endpoint_id(self) -> str | None:
        return self.active_endpoint_id

    def set_active_llm_endpoint_id(self, endpoint_id: str) -> None:
        self.active_endpoint_id = str(endpoint_id)



class PalLLMNoFallbackTests(unittest.TestCase):
    def test_llm_discovery_covers_status_and_current_endpoint_queries(self) -> None:
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(_fake_endpoint("alpha", "alpha-model"),)),
            settings_repository=_MemorySettingsRepository("alpha"),
            endpoint_invoker=_FailoverInvoker(),
        )
        core = build_core()
        register_execution_with_core(core.context)
        register_llm_with_core(core.context, runtime)
        for module in ("execution", "llm"):
            core.publish_module_capabilities(module)
        execution = core.context.execution_runtime
        try:
            queries = {
                "llm_status": "inspect_llm",
                "llm status": "inspect_llm",
                "show llm status": "inspect_llm",
                "current llm endpoint": "inspect_llm",
                "active llm endpoint": "inspect_llm",
                "check llm model": "inspect_llm",
                "inspect_llm": "inspect_llm",
                "list llm models": "inspect_llm",
                "show llm endpoint": "inspect_llm",
                "llm endpoint details": "inspect_llm",
            }
            for query, expected in queries.items():
                with self.subTest(query=query):
                    search = execution.execute(CapabilityCall(name="op_tool_search", args={"query": query}))
                    self.assertEqual(search.status, "ok")
                    hits = {hit["alias"]: hit for hit in search.structured["hits"]}
                    self.assertIn(expected, hits)
                    if query in ("llm_status", "llm status", "current llm endpoint", "inspect_llm"):
                        self.assertEqual(list(hits), [expected])
                    self.assertTrue(hits[expected]["input_contract"])
            active = execution.execute(CapabilityCall(name="op_tool_call", args={
                "name": "inspect_llm", "args": {},
            }))
            self.assertEqual(active.status, "ok")
            self.assertEqual(active.structured["configured_active_endpoint_id"], "alpha")
            for query in ("git status", "llm switch endpoint", "llm send attachment"):
                with self.subTest(query=query):
                    self.assertEqual(execution._search_keywords(execution.registry_generation, {"query": query})["hits"], [])
                    search = execution.execute(CapabilityCall(name="op_tool_search", args={"query": query}))
                    if query == "llm switch endpoint":
                        self.assertTrue(search.structured["hits"])
                        self.assertTrue(all("switch" in hit["unmatched_terms"] for hit in search.structured["hits"]))
                        self.assertTrue(all(hit["execution"]["effect_kind"] == "local_read" for hit in search.structured["hits"]))
                        self.assertIn("not proof", search.structured["usage_hint"])
                    else:
                        self.assertEqual(search.structured["hits"], [])
            self.assertEqual(runtime.active_endpoint_id, "alpha")
        finally:
            execution.shutdown()

    def test_legacy_fallback_setting_cannot_change_selected_endpoint(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            handle = open_runtime(Path(tmpdir))
            try:
                broken = _fake_endpoint("broken", "broken-model")
                working = _fake_endpoint("working", "working-model")
                invoker = _FailoverInvoker()
                runtime = LLMRuntime(
                    endpoint_resolver=EndpointResolver(endpoints=(broken, working)),
                    settings_repository=RuntimeSettingRepository(),
                    endpoint_invoker=invoker,
                )
                runtime.set_active_endpoint("broken")
                RuntimeSettingRepository().set(LLM_ENDPOINT_FALLBACK_SETTING_KEY, "on")
                request = request_ir_from_prompt(messages=[{"role": "user", "content": "hi"}], max_output_tokens=64)

                first = runtime._generate_response(request)
                second = runtime._generate_response(request)

                self.assertEqual(first.finish_reason, LLMFinishReason.ERROR)
                self.assertEqual(second.finish_reason, LLMFinishReason.ERROR)
                self.assertEqual(invoker.calls, ["broken"] * 6)
                self.assertEqual(runtime.active_endpoint_id, "broken")
                self.assertEqual(RuntimeSettingRepository().get_active_llm_endpoint_id(), "broken")
            finally:
                asyncio.run(handle.stop_async())

    def test_profile_preferred_missing_does_not_fall_back_to_active_endpoint(self) -> None:
        settings = _MemorySettingsRepository()
        settings.active_endpoint_id = "active"
        active = _fake_endpoint("active", "active-model")
        other = _fake_endpoint("other", "other-model")
        invoker = _FailoverInvoker()
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(other, active)),
            settings_repository=settings,
            endpoint_invoker=invoker,
        )

        outcome = runtime._generate_response(
            request_ir_from_prompt(
                messages=[{"role": "user", "content": "hi"}],
                max_output_tokens=64,
                metadata={"preferred_endpoint_id": "missing", "preferred_endpoint_source": "profile"},
            )
        )

        self.assertEqual(outcome.finish_reason, LLMFinishReason.ERROR)
        self.assertIn("unavailable", outcome.text)
        self.assertEqual(invoker.calls, [])
        self.assertEqual(runtime.active_endpoint_id, "active")

    def test_profile_preferred_failure_does_not_fall_back_to_active_endpoint(self) -> None:
        settings = _MemorySettingsRepository()
        settings.active_endpoint_id = "active"
        active = _fake_endpoint("active", "active-model")
        broken = _fake_endpoint("broken", "broken-model")
        other = _fake_endpoint("other", "other-model")
        invoker = _FailoverInvoker()
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(active, broken, other)),
            settings_repository=settings,
            endpoint_invoker=invoker,
            endpoint_retry_attempts=1,
        )

        outcome = runtime._generate_response(
            request_ir_from_prompt(
                messages=[{"role": "user", "content": "hi"}],
                max_output_tokens=64,
                metadata={"preferred_endpoint_id": "broken", "preferred_endpoint_source": "profile"},
            )
        )

        self.assertEqual(outcome.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(outcome.response.message.metadata["failure_kind"], "unknown")
        self.assertEqual(outcome.response.message.metadata["error_type"], "RuntimeError")
        self.assertIn("broken endpoint", outcome.text)
        self.assertNotIn("Traceback", outcome.text)
        self.assertIn("Traceback", outcome.response.message.metadata["error_diagnostic"])
        self.assertEqual(invoker.calls, ["broken"])
        self.assertEqual(runtime.active_endpoint_id, "active")

    def test_profile_preferred_missing_does_not_resolve_budget_from_active_endpoint(self) -> None:
        settings = _MemorySettingsRepository()
        settings.active_endpoint_id = "active"
        active = _fake_endpoint("active", "active-model")
        active.max_output_tokens = 777
        other = _fake_endpoint("other", "other-model")
        other.max_output_tokens = 555
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(other, active)),
            settings_repository=settings,
            endpoint_invoker=_FailoverInvoker(),
        )

        self.assertEqual(
            runtime.resolve_max_output_tokens(preferred_endpoint_id="missing", preferred_endpoint_source="profile"),
            None,
        )
        facts = runtime._endpoint_facts(preferred_endpoint_id="missing", preferred_endpoint_source="profile")
        self.assertEqual(facts["endpoint_id"], "missing")
        self.assertIsNone(facts["max_output_tokens"])
        self.assertFalse(facts["supports_vision"])
        self.assertEqual(facts["input_modalities"], [])
        self.assertEqual(facts["capabilities"], {})

    def test_endpoint_facts_preserve_declared_model_capabilities(self) -> None:
        settings = _MemorySettingsRepository()
        settings.active_endpoint_id = "vision"
        endpoint = _fake_endpoint("vision", "vision-model")
        endpoint.supports_vision = True
        endpoint.input_modalities_blob = ["text", "image"]
        endpoint.output_modalities_blob = ["text"]
        endpoint.capabilities_blob = {"image_detail": "high"}
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(endpoint,)),
            settings_repository=settings,
            endpoint_invoker=_FailoverInvoker(),
        )

        facts = runtime._endpoint_facts()

        self.assertTrue(facts["supports_tools"])
        self.assertTrue(facts["supports_vision"])
        self.assertEqual(facts["input_modalities"], ["text", "image"])
        self.assertEqual(facts["output_modalities"], ["text"])
        self.assertEqual(facts["capabilities"], {"image_detail": "high"})

    def test_image_request_does_not_fall_back_to_another_vision_endpoint(self) -> None:
        class _Invoker:
            def __init__(self) -> None:
                self.calls: list[str] = []

            def invoke(self, endpoint, request, **kwargs):
                _ = request, kwargs
                self.calls.append(endpoint.endpoint_id)
                if endpoint.endpoint_id == "vision-primary":
                    raise RuntimeError("primary unavailable")
                return generation_result_from_values(text="vision fallback").response, ()

        settings = _MemorySettingsRepository()
        settings.active_endpoint_id = "vision-primary"
        primary = _fake_endpoint("vision-primary", "vision-primary-model")
        primary.supports_vision = True
        primary.input_modalities_blob = ["text", "image"]
        text_only = _fake_endpoint("text-only", "text-only-model")
        fallback = _fake_endpoint("vision-fallback", "vision-fallback-model")
        fallback.supports_vision = True
        fallback.input_modalities_blob = ["text", "image"]
        invoker = _Invoker()
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(primary, text_only, fallback)),
            settings_repository=settings,
            endpoint_invoker=invoker,
            endpoint_retry_attempts=1,
        )
        request = request_ir_from_prompt(
            messages=[
                {
                    "role": "user",
                    "content": [
                        {"type": "text", "text": "look"},
                        {
                            "type": "input_image",
                            "image_url": "data:image/png;base64,AA==",
                        },
                    ],
                }
            ],
            max_output_tokens=64,
        )

        result = runtime._generate_response(request)

        self.assertEqual(result.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(invoker.calls, ["vision-primary"])

    def test_image_request_fails_without_invoking_text_only_endpoint(self) -> None:
        settings = _MemorySettingsRepository()
        settings.active_endpoint_id = "text-only"
        endpoint = _fake_endpoint("text-only", "text-only-model")
        invoker = _FailoverInvoker()
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(endpoint,)),
            settings_repository=settings,
            endpoint_invoker=invoker,
        )
        request = request_ir_from_prompt(
            messages=[
                {
                    "role": "user",
                    "content": [
                        {
                            "type": "input_image",
                            "image_url": "data:image/png;base64,AA==",
                        }
                    ],
                }
            ],
            max_output_tokens=64,
        )

        result = runtime._generate_response(request)

        self.assertEqual(result.finish_reason, LLMFinishReason.ERROR)
        self.assertIn("unavailable", result.text)
        self.assertEqual(invoker.calls, [])

    def test_endpoint_fallback_policy_none_uses_only_selected_endpoint(self) -> None:
        settings = _MemorySettingsRepository()
        settings.active_endpoint_id = "broken"
        broken = _fake_endpoint("broken", "broken-model")
        working = _fake_endpoint("working", "working-model")
        invoker = _FailoverInvoker()
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(broken, working)),
            settings_repository=settings,
            endpoint_invoker=invoker,
            endpoint_retry_attempts=1,
        )

        outcome = runtime._generate_response(
            request_ir_from_prompt(
                messages=[{"role": "user", "content": "hi"}],
                max_output_tokens=64,
                metadata={"endpoint_fallback_policy": "none"},
            )
        )

        self.assertEqual(outcome.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(outcome.response.message.metadata["failure_kind"], "unknown")
        self.assertEqual(outcome.response.message.metadata["error_type"], "RuntimeError")
        self.assertIn("broken endpoint", outcome.text)
        self.assertNotIn("Traceback", outcome.text)
        self.assertIn("Traceback", outcome.response.message.metadata["error_diagnostic"])
        self.assertEqual(invoker.calls, ["broken"])

    def test_timeout_error_exhausts_retries_on_selected_endpoint(self) -> None:
        class _Invoker:
            def __init__(self) -> None:
                self.calls: list[str] = []

            def invoke(self, endpoint, request, **kwargs):
                _ = request, kwargs
                self.calls.append(endpoint.endpoint_id)
                if endpoint.endpoint_id == "slow":
                    raise TimeoutError("timed out waiting for provider response")
                return generation_result_from_values(text=f"ok:{endpoint.endpoint_id}").response, ()

            def invoke_stream(self, endpoint, request):
                raise NotImplementedError

        slow = _fake_endpoint("slow", "slow-model")
        working = _fake_endpoint("working", "working-model")
        invoker = _Invoker()
        events: list[dict[str, object]] = []
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(slow, working)),
            settings_repository=_MemorySettingsRepository("slow"),
            endpoint_invoker=invoker,
            endpoint_retry_attempts=3,
            event_sink=events.append,
        )

        outcome = runtime._generate_response(request_ir_from_prompt(messages=[{"role": "user", "content": "hi"}], max_output_tokens=64))

        self.assertEqual(outcome.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(invoker.calls, ["slow", "slow", "slow"])
        self.assertEqual(events[0]["phase"], "llm_endpoint_attempt_failed")
        self.assertEqual(events[0]["error_kind"], "timeout")
        self.assertEqual(events[3]["phase"], "llm_endpoint_exhausted")
        self.assertEqual(events[3]["reason"], "timeout")
        self.assertNotIn("llm_endpoint_fallback_succeeded", [event["phase"] for event in events])

    def test_bad_request_skips_identical_retry_without_fallback(self) -> None:
        class _Invoker:
            def __init__(self) -> None:
                self.calls: list[str] = []

            def invoke(self, endpoint, request, **kwargs):
                _ = request, kwargs
                self.calls.append(endpoint.endpoint_id)
                if endpoint.endpoint_id == "malformed":
                    raise RuntimeError("Error code: 400 - invalid tool continuation")
                return generation_result_from_values(text=f"ok:{endpoint.endpoint_id}").response, ()

            def invoke_stream(self, endpoint, request):
                raise NotImplementedError

        malformed = _fake_endpoint("malformed", "deepseek-v4-flash")
        working = _fake_endpoint("working", "working-model")
        invoker = _Invoker()
        events: list[dict[str, object]] = []
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(malformed, working)),
            settings_repository=_MemorySettingsRepository("malformed"),
            endpoint_invoker=invoker,
            endpoint_retry_attempts=3,
            event_sink=events.append,
        )

        outcome = runtime._generate_response(
            request_ir_from_prompt(
                messages=[{"role": "user", "content": "hi"}],
                max_output_tokens=64,
            )
        )

        self.assertEqual(outcome.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(invoker.calls, ["malformed"])
        self.assertEqual(events[0]["error_kind"], "bad_request")
        self.assertEqual(events[1]["phase"], "llm_endpoint_exhausted")
        self.assertEqual(events[1]["reason"], "bad_request")

    def test_item_conflict_does_not_retry_the_same_history(self) -> None:
        class Invoker:
            calls = 0

            def invoke(self, endpoint, request, **kwargs):
                self.calls += 1
                raise RuntimeError("Error code: 409 - invalid_request_error / item_conflict")

        invoker = Invoker()
        endpoint = _fake_endpoint("conflict", "gpt-6.2-sol")
        runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint,)), _MemorySettingsRepository("conflict"),
                             endpoint_invoker=invoker, endpoint_retry_attempts=3)
        outcome = runtime._generate_response(request_ir_from_prompt(
            messages=[{"role": "user", "content": "hi"}], max_output_tokens=64))
        self.assertEqual(invoker.calls, 1)
        self.assertEqual(outcome.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(outcome.response.message.metadata["failure_kind"], "item_conflict")
        self.assertIn("409 item_conflict", outcome.text)

    def test_generation_timeout_never_switches_endpoint(self) -> None:
        class _BlockingInvoker:
            def __init__(self) -> None:
                self.calls: list[str] = []

            def invoke(self, endpoint, request, **kwargs):
                _ = request, kwargs
                self.calls.append(endpoint.endpoint_id)
                if endpoint.endpoint_id == "blocked":
                    raise TimeoutError("provider exceeded configured timeout")
                return generation_result_from_values(text=f"ok:{endpoint.endpoint_id}").response, ()

            def invoke_updates(self, endpoint, request, **kwargs):
                from pal.llm.ir import LLMResponseDeltaKind, LLMResponseUpdate

                response, _ = self.invoke(endpoint, request, **kwargs)
                yield LLMResponseUpdate(response, delta_kind=LLMResponseDeltaKind.STATE)

        blocked = _fake_endpoint("blocked", "blocked-model")
        working = _fake_endpoint("working", "working-model")
        invoker = _BlockingInvoker()
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(blocked, working)),
            settings_repository=_MemorySettingsRepository("blocked"),
            endpoint_invoker=invoker,
            endpoint_retry_attempts=1,
        )
        request = request_ir_from_prompt(
            messages=[{"role": "user", "content": "hi"}],
            max_output_tokens=64,
            metadata={"timeout_seconds": 1},
        )

        outcome = asyncio.run(collect_generation(runtime.generate(request)))

        self.assertEqual(outcome.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(invoker.calls, ["blocked"])

    def test_runtime_selection_remains_available_to_control_plane(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            handle = open_runtime(Path(tmpdir))
            try:
                alpha = _fake_endpoint("alpha", "alpha-model")
                beta = _fake_endpoint("beta", "beta-model")
                runtime = LLMRuntime(
                    endpoint_resolver=EndpointResolver(endpoints=(alpha, beta)),
                    settings_repository=RuntimeSettingRepository(),
                    endpoint_invoker=_FailoverInvoker(),
                )
                runtime.set_active_endpoint("beta")
                provider = LLMIntrospectionProvider(runtime=runtime)
                self.assertFalse(hasattr(provider, "set_active_endpoint"))
                self.assertEqual(runtime.active_endpoint_id, "beta")
                self.assertEqual(RuntimeSettingRepository().get_active_llm_endpoint_id(), "beta")
            finally:
                asyncio.run(handle.stop_async())

    def test_set_active_endpoint_is_not_discoverable_or_callable_by_llm(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            handle = open_runtime(Path(tmpdir))
            try:
                alpha = _fake_endpoint("alpha", "alpha-model")
                beta = _fake_endpoint("beta", "beta-model")
                runtime = LLMRuntime(
                    endpoint_resolver=EndpointResolver(endpoints=(alpha, beta)),
                    settings_repository=RuntimeSettingRepository(),
                    endpoint_invoker=_FailoverInvoker(),
                )
                core = build_core()
                register_execution_with_core(core.context)
                core.publish_module_capabilities("execution")
                register_llm_with_core(core.context, runtime)
                core.publish_module_capabilities("llm")

                search = core.context.execution_runtime.execute(
                    CapabilityCall(name="op_tool_search", args={"query": "active llm endpoint", "top_k": 5})
                )
                self.assertEqual(search.status, "ok")
                hit_names = [item["alias"] for item in search.structured["hits"]]
                self.assertNotIn("set_active_llm_endpoint", hit_names)

                read = core.context.execution_runtime.execute(
                    CapabilityCall(name="op_tool_read", args={"name": "set_active_llm_endpoint"})
                )
                self.assertNotEqual(read.status, "ok")

                call = core.context.execution_runtime.execute(
                    CapabilityCall(
                        name="op_tool_call",
                        args={"name": "set_active_llm_endpoint", "args": {"name": "beta"}},
                    )
                )
                self.assertNotEqual(call.status, "ok")
                self.assertIsNone(RuntimeSettingRepository().get_active_llm_endpoint_id())
            finally:
                asyncio.run(handle.stop_async())


if __name__ == "__main__":
    unittest.main()
