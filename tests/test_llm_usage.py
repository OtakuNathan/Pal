from __future__ import annotations
from contextlib import contextmanager
from pal.llm.portable_settings import PortableSettingsSnapshots
from tests.core_factory import build_core

import asyncio
from dataclasses import dataclass
from types import SimpleNamespace
import unittest
from unittest.mock import AsyncMock

from telegramify_markdown import convert

from pal.control import ControlEvent, ControlPlane
from tests.legacy_host.runtime import PalCore
from tests.legacy_host.llm_registration import register_with_core as register_llm_with_core
from pal.llm.capabilities import (
    LLMIntrospectionProvider,
    render_llm_status,
)
from pal.llm.contracts import generation_result_from_values, request_ir_from_prompt
from pal.llm.ir import WireShape
from pal.llm.runtime import EndpointResolver, LLMRuntime
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext, _JSONFrame as JSONFrame
from pal.llm.shapes.builder import usage_from_mapping
from pal.shared import EventKind, IntrospectionCall, SourceKind


@dataclass
class _Settings(PortableSettingsSnapshots):
    active_endpoint_id: str | None = "primary"
    think_level: str = "balanced"

    def get(self, setting_key):
        return None

    def set(self, setting_key, setting_value):
        return setting_value

    @contextmanager
    def selection_transaction(self):
        yield

    def get_think_level(self, endpoint_id: str) -> str:
        _ = endpoint_id
        return self.think_level

    def set_think_level(self, endpoint_id: str, think_level: str) -> None:
        _ = endpoint_id
        self.think_level = str(think_level)

    def get_active_llm_endpoint_id(self) -> str | None:
        return self.active_endpoint_id

    def set_active_llm_endpoint_id(self, endpoint_id: str) -> None:
        self.active_endpoint_id = str(endpoint_id)


class _UsageInvoker:
    def __init__(self, outcome: generation_result_from_values) -> None:
        self.outcome = outcome

    def invoke(self, endpoint, request, *, stream=False, timeout_seconds=180.0):
        _ = endpoint, request, stream, timeout_seconds
        return self.outcome.response, ()

    def invoke_updates(self, endpoint, request, *, timeout_seconds=180.0):
        raise AssertionError("streaming was not expected")


class _FailingInvoker:
    def invoke(self, endpoint, request, *, stream=False, timeout_seconds=180.0):
        _ = endpoint, request, stream, timeout_seconds
        raise RuntimeError("provider failed")

    def invoke_updates(self, endpoint, request, *, timeout_seconds=180.0):
        raise AssertionError("streaming was not expected")


def _endpoint(endpoint_id: str = "primary"):
    return SimpleNamespace(
        endpoint_id=endpoint_id,
        provider="openai",
        model_id="test-model",
        display_name="Test model",
        wire_shape="openai_completion",
        transport="http",
        base_url="https://example.test/v1",
        auth_kind="api_key_ref",
        credential_ref="TEST_LLM_API_KEY",
        context_window=32_000,
        max_output_tokens=4_096,
        thinking_levels_blob=["off", "medium", "high"],
        default_thinking_level="medium",
        supports_tools=True,
        supports_streaming=False,
        supports_vision=False,
        priority=0,
        enabled=True,
        capabilities_blob={},
        input_modalities_blob=[],
        output_modalities_blob=[],
        notes=None,
    )


class LLMUsageNormalizationTests(unittest.TestCase):
    def test_openai_usage_splits_cached_uncached_write_and_reasoning_tokens(self) -> None:
        usage = usage_from_mapping({
            "prompt_tokens": 1_000,
            "completion_tokens": 300,
            "prompt_tokens_details": {"cached_tokens": 800, "cache_write_tokens": 50},
            "completion_tokens_details": {"reasoning_tokens": 200},
            "cost": 1.25,
        })

        self.assertEqual(usage.input_tokens, 1_000)
        self.assertEqual(usage.uncached_input_tokens, 150)
        self.assertEqual(usage.cached_input_tokens, 800)
        self.assertEqual(usage.cache_write_input_tokens, 50)
        self.assertEqual(usage.output_tokens, 300)
        self.assertEqual(usage.reasoning_tokens, 200)
        self.assertTrue(usage.reasoning_tokens_reported)
        self.assertAlmostEqual(usage.cost, 1.25)
        self.assertTrue(usage.reported)

    def test_openai_responses_usage_reads_output_reasoning_tokens(self) -> None:
        usage = usage_from_mapping({
            "input_tokens": 1_000,
            "output_tokens": 300,
            "input_tokens_details": {"cached_tokens": 800},
            "output_tokens_details": {"reasoning_tokens": 200},
        })

        self.assertEqual(usage.input_tokens, 1_000)
        self.assertEqual(usage.cached_input_tokens, 800)
        self.assertEqual(usage.output_tokens, 300)
        self.assertEqual(usage.reasoning_tokens, 200)
        self.assertTrue(usage.reasoning_tokens_reported)
        self.assertTrue(usage.reported)

    def test_anthropic_usage_reads_thinking_token_breakdown(self) -> None:
        usage = usage_from_mapping({
            "input_tokens": 1_000,
            "output_tokens": 300,
            "output_tokens_details": {"thinking_tokens": 200},
        })

        self.assertEqual(usage.output_tokens, 300)
        self.assertEqual(usage.reasoning_tokens, 200)
        self.assertTrue(usage.reasoning_tokens_reported)

    def test_explicit_zero_reasoning_is_distinct_from_missing_breakdown(self) -> None:
        explicit_zero = usage_from_mapping({
            "output_tokens": 20,
            "output_tokens_details": {"thinking_tokens": 0},
        })
        unavailable = usage_from_mapping({"output_tokens": 20})

        self.assertEqual(explicit_zero.reasoning_tokens, 0)
        self.assertTrue(explicit_zero.reasoning_tokens_reported)
        self.assertEqual(unavailable.reasoning_tokens, 0)
        self.assertFalse(unavailable.reasoning_tokens_reported)

    def test_anthropic_usage_combines_separate_input_categories(self) -> None:
        usage = usage_from_mapping({
            "input_tokens": 100,
            "cache_read_input_tokens": 800,
            "cache_creation_input_tokens": 100,
            "output_tokens": 50,
        })

        self.assertEqual(usage.input_tokens, 1_000)
        self.assertEqual(usage.uncached_input_tokens, 100)
        self.assertEqual(usage.cached_input_tokens, 800)
        self.assertEqual(usage.cache_write_input_tokens, 100)
        self.assertEqual(usage.output_tokens, 50)
        self.assertFalse(usage.reasoning_tokens_reported)
        self.assertTrue(usage.reported)

    def test_missing_usage_is_distinguishable_from_reported_zero(self) -> None:
        self.assertFalse(usage_from_mapping(None).reported)
        reported_zero = usage_from_mapping({})
        self.assertTrue(reported_zero.reported)
        self.assertEqual(reported_zero.input_tokens, 0)

    def test_openai_terminal_stream_usage_chunk_is_normalized(self) -> None:
        codec = codec_for_shape(WireShape.OPENAI_COMPLETION)
        updates = list(codec.decode(
            [
                JSONFrame(0, {
                    "choices": [{"delta": {"content": "ok"}, "finish_reason": "stop"}],
                }),
                JSONFrame(1, {
                    "choices": [],
                    "usage": {
                        "prompt_tokens": 100,
                        "completion_tokens": 20,
                        "prompt_tokens_details": {"cached_tokens": 75},
                    },
                }),
            ],
            ShapeContext(
                wire_shape=WireShape.OPENAI_COMPLETION,
                endpoint_id="primary",
                model_id="test-model",
            ),
        ))
        usage = updates[-1].response.usage
        self.assertEqual(usage.input_tokens, 100)
        self.assertEqual(usage.uncached_input_tokens, 25)
        self.assertEqual(usage.cached_input_tokens, 75)
        self.assertEqual(usage.output_tokens, 20)
        self.assertTrue(usage.reported)


class LLMUsageLedgerTests(unittest.TestCase):
    def test_llm_queries_do_not_refresh_or_activate_an_endpoint(self) -> None:
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(_endpoint(),)),
            settings_repository=_Settings(),
            endpoint_invoker=_FailingInvoker(),
            endpoint_retry_attempts=1,
        )
        runtime.refresh_runtime_settings = lambda: self.fail(  # type: ignore[method-assign]
            "read-only LLM query refreshed runtime settings"
        )

        provider = LLMIntrospectionProvider(runtime=runtime)
        result = provider.think_level(IntrospectionCall(name="inspect_llm_thinking_level"))
        active = provider.inspect(IntrospectionCall(name="inspect_llm"))

        self.assertEqual(result.status, "ok")
        self.assertEqual(result.structured["endpoint_id"], "primary")
        self.assertEqual(active.status, "ok")
        self.assertEqual(active.structured["effective_primary_endpoint_id"], "primary")

    def test_runtime_ledger_and_status_expose_cache_statistics(self) -> None:
        outcome = generation_result_from_values(
            text="ok",
            input_tokens=1_000,
            uncached_input_tokens=150,
            cached_input_tokens=800,
            cache_write_input_tokens=50,
            output_tokens=300,
            reasoning_tokens=200,
            cost=1.25,
            usage_reported=True,
        )
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(_endpoint(),)),
            settings_repository=_Settings(),
            endpoint_invoker=_UsageInvoker(outcome),
            endpoint_retry_attempts=1,
        )

        result = runtime._generate_response(
            request_ir_from_prompt(
                messages=[{"role": "user", "content": "hello"}],
                max_output_tokens=128,
            )
        )
        snapshot = runtime.usage_snapshot()

        self.assertEqual(result.provider_response_count, 1)
        self.assertEqual(snapshot["request_count"], 1)
        self.assertEqual(snapshot["provider_request_count"], 1)
        self.assertEqual(snapshot["input_tokens"], 1_000)
        self.assertEqual(snapshot["cached_input_tokens"], 800)
        self.assertEqual(snapshot["reasoning_tokens"], 200)
        self.assertAlmostEqual(snapshot["cache_hit_rate"], 0.8)
        self.assertAlmostEqual(snapshot["usage_reporting_rate"], 1.0)
        self.assertAlmostEqual(snapshot["reasoning_usage_reporting_rate"], 1.0)
        self.assertEqual(snapshot["by_endpoint"][0]["endpoint_id"], "primary")
        self.assertEqual(snapshot["by_endpoint"][0]["latest_input_tokens"], 1_000)
        self.assertEqual(snapshot["by_endpoint"][0]["latest_output_tokens"], 300)
        self.assertTrue(snapshot["by_endpoint"][0]["latest_usage_reported"])
        self.assertEqual(
            snapshot["by_endpoint"][0]["latest_provider_response_count"],
            1,
        )

        provider = LLMIntrospectionProvider(runtime=runtime)
        status = provider.handle_status_control_action(None)
        message, _ = convert(status["message"])
        self.assertIn("🤖 LLM status", message)
        self.assertIn("🧠 Context", message)
        self.assertIn("Last request context: 1,300 / 32,000 tokens (4.1%)", message)
        self.assertIn("Input: 1,000 · Output: 300", message)
        self.assertIn("📡 Requests", message)
        self.assertIn("💾 Prompt cache", message)
        self.assertIn("Prompt cache token ratio: 80.0%", message)
        self.assertIn("Prompt cache request hit rate: 100.0%", message)
        self.assertIn("🗣️ Output", message)
        self.assertIn("Output tokens: 300 total; 200 reasoning", message)
        self.assertIn("💰 Billing", message)
        self.assertIn("🔌 By endpoint", message)
        self.assertIn("1 successful", message)
        self.assertEqual(status["usage"]["cached_input_tokens"], 800)

        introspection = provider.usage(IntrospectionCall(name="inspect_llm_usage"))
        self.assertEqual(introspection.structured["usage"]["input_tokens"], 1_000)
        self.assertNotIn("by_endpoint", introspection.structured["usage"])
        self.assertNotIn("latest_input_tokens", introspection.structured["usage"])
        self.assertIn("cost_complete", introspection.structured["usage"])
        detail = provider.usage(IntrospectionCall(name="inspect_llm_usage", args={"view": "detail", "endpoint_id": "primary"}))
        self.assertEqual(detail.structured["usage"]["latest_input_tokens"], 1_000)
        self.assertNotIn("by_endpoint", detail.structured["usage"])
        missing = provider.usage(IntrospectionCall(name="inspect_llm_usage", args={"endpoint_id": "missing"}))
        self.assertEqual(missing.structured["reason"], "no_recorded_usage")

    def test_failed_request_and_provider_attempt_are_counted_separately(self) -> None:
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(_endpoint(),)),
            settings_repository=_Settings(),
            endpoint_invoker=_FailingInvoker(),
            endpoint_retry_attempts=1,
        )

        outcome = runtime._generate_response(
            request_ir_from_prompt(
                messages=[{"role": "user", "content": "hello"}],
                max_output_tokens=128,
            )
        )
        snapshot = runtime.usage_snapshot()

        self.assertEqual(outcome.finish_reason, "error")
        self.assertEqual(snapshot["request_count"], 1)
        self.assertEqual(snapshot["successful_request_count"], 0)
        self.assertEqual(snapshot["failed_request_count"], 1)
        self.assertEqual(snapshot["provider_request_count"], 1)
        self.assertEqual(snapshot["failed_attempt_count"], 1)
        self.assertEqual(snapshot["by_endpoint"][0]["failed_request_count"], 1)

    def test_status_groups_repeated_cache_breakpoint_labels(self) -> None:
        for labels, expected in (
            ([], "Breakpoints: -"),
            (["stable", "tail_current"], "Breakpoints: stable, tail_current"),
            (
                ["stable", "tail_previous", "anchor_fixed", "tail_previous", "tail_current"],
                "Breakpoints: stable, tail_previous ×2, anchor_fixed, tail_current",
            ),
        ):
            with self.subTest(labels=labels):
                policy = {"breakpoints": list(labels)}
                status = render_llm_status({"usage": {"prompt_cache_policy": policy}})
                message, _ = convert(status)
                self.assertIn(expected, message.splitlines())
                self.assertEqual(policy["breakpoints"], labels)

    def test_status_does_not_borrow_latest_context_from_another_endpoint(self) -> None:
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(
                endpoints=(_endpoint("primary"), _endpoint("secondary")),
            ),
            settings_repository=_Settings(),
            endpoint_invoker=_UsageInvoker(generation_result_from_values(text="ok")),
            endpoint_retry_attempts=1,
        )
        runtime.usage_ledger.record_success(
            endpoint_id="primary",
            model_id="test-model",
            provider="openai",
            usage=generation_result_from_values(
                text="ok",
                input_tokens=1_000,
                output_tokens=300,
                usage_reported=True,
            ).response.usage,
            provider_response_count=1,
        )
        runtime.set_active_endpoint("secondary")

        status = LLMIntrospectionProvider(runtime=runtime).handle_status_control_action(None)

        message, _ = convert(status["message"])
        self.assertIn("Last request context: unavailable / 32,000 tokens", message)
        self.assertNotIn("Last request context: 1,300", message)

    def test_status_marks_missing_reasoning_breakdown_unavailable(self) -> None:
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(_endpoint(),)),
            settings_repository=_Settings(),
            endpoint_invoker=_UsageInvoker(
                generation_result_from_values(
                    text="ok",
                    input_tokens=1_000,
                    output_tokens=300,
                    usage_reported=True,
                )
            ),
            endpoint_retry_attempts=1,
        )
        runtime._generate_response(
            request_ir_from_prompt(
                messages=[{"role": "user", "content": "hello"}],
                max_output_tokens=128,
            )
        )

        status = LLMIntrospectionProvider(runtime=runtime).handle_status_control_action(None)

        message, _ = convert(status["message"])
        self.assertIn("Output tokens: 300 total; reasoning unavailable", message)

    def test_status_command_reports_runtime_activity_and_llm_usage(self) -> None:
        runtime = LLMRuntime(
            endpoint_resolver=EndpointResolver(endpoints=(_endpoint(),)),
            settings_repository=_Settings(),
            endpoint_invoker=_UsageInvoker(generation_result_from_values(text="ok")),
            endpoint_retry_attempts=1,
        )
        core = build_core()
        register_llm_with_core(core.context, runtime)
        from tests.legacy_host.capabilities import register_with_core as register_core
        from tests.control_factory import build_control_plane
        register_core(core)
        action = build_control_plane().parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/status"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "show_status")
        self.assertEqual(action.target_scope, "runtime")
        core._deliver_control_delivery_async = AsyncMock()
        asyncio.run(core.handle_control_action_async(action))
        core._deliver_control_delivery_async.assert_awaited_once()
        message, entities = convert(core._deliver_control_delivery_async.await_args.args[0].text)
        utf16 = message.encode("utf-16-le")

        def entity_text(entity):
            return utf16[2 * entity.offset:2 * (entity.offset + entity.length)].decode("utf-16-le")

        bold = {entity_text(entity) for entity in entities if entity.type == "bold"}
        blocks = [entity_text(entity) for entity in entities if entity.type == "blockquote"]
        self.assertTrue({"State", "Input", "Output", "Breakpoints", "💾 Prompt cache"} <= bold)
        self.assertTrue(any("State: idle\nActive turns: 0\nQueued messages: 0" in block for block in blocks))
        self.assertTrue(any(block.startswith("Prompt cache token ratio: 0.0%") for block in blocks))
        self.assertTrue(any("Breakpoints: -" in block and "Prompt cache token ratio:" not in block for block in blocks))
        self.assertFalse(any("State: idle" in block and "Breakpoints:" in block for block in blocks))
        self.assertIn("State: idle", message)
        self.assertIn("Active turns: 0", message)
        self.assertIn("Queued messages: 0", message)
        self.assertIn("LLM status", message)


if __name__ == "__main__":
    unittest.main()
