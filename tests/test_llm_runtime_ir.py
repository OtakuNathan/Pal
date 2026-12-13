from __future__ import annotations
from contextlib import contextmanager
from pal.llm.contracts import collect_generation
from pal.shared.ports import PortRegistry

import asyncio
import json
import os
import sqlite3
import tempfile
import time
import unittest
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace
from tests.llm_fakes import NonStreamingLLM
from tests.core_factory import build_context
from pal.memory.service import MemoryService
from pal.core.turns import TurnContinuation
from tests.legacy_host.turn_state import AgentTurnRuntimeState
from unittest.mock import patch

from pal.core.runtime_config import RuntimeConfig
from tests.legacy_host.turn_executor import TurnExecutor
from pal.core.turns import LLMRequestEffect
from pal.llm.contracts import LLMGenerationResult, LLMPreflightRequest
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import (
    GenerationPolicyIR,
    LLMFinishReason,
    LLMMessageIR,
    LLMRequestIR,
    LLMResponseDeltaKind,
    LLMResponseIR,
    LLMResponseUpdate,
    MessageRole,
    TextPartIR,
)
from pal.llm.models import LLMEndpointModel
from pal.llm.model_hooks import ModelHook, ModelHookRegistry
from pal.llm.response_hooks import ProviderResponseHookError
from pal.llm.repository import RuntimeSettingRepository
from pal.llm.runtime import EndpointResolver, LLMRuntime
from pal.llm.shapes.base import _JSONFrame
from pal.llm.transport import (
    LLMEndpointSpecStaleError,
    LLMProviderStartedError,
    LLMStreamCancelledError,
    LLMStreamControl,
)
from pal.shared import PromptAssemblyContext


def _endpoint(
    endpoint_id: str = "ep",
    *,
    model_id: str = "test-model",
    provider: str = "test",
) -> LLMEndpointModel:
    return LLMEndpointModel(
        endpoint_id=endpoint_id,
        provider=provider,
        model_id=model_id,
        display_name="Test",
        wire_shape="openai_completion",
        base_url="https://example.test",
        auth_kind="api_key_ref",
        credential_ref="key",
        context_window=10_000,
        max_output_tokens=1_000,
        thinking_levels_blob=["off", "low", "high"],
        default_thinking_level="low",
        supports_tools=True,
        supports_streaming=True,
        supports_vision=False,
        input_modalities_blob=["text"],
        output_modalities_blob=["text"],
        priority=0,
        enabled=True,
        capabilities_blob={},
    )


def _request(text: str = "hello") -> LLMRequestIR:
    return LLMRequestIR(
        messages=(LLMMessageIR(MessageRole.USER, (TextPartIR(text),)),),
        tools=(),
        policy=GenerationPolicyIR(max_output_tokens=100),
    )


class _Settings:
    def __init__(self, active="ep") -> None:
        self.values: dict[str, str] = {"active": active}

    def get_active_llm_endpoint_id(self) -> str | None:
        return self.values.get("active")

    def set_active_llm_endpoint_id(self, value: str) -> None:
        self.values["active"] = value

    def get(self, setting_key):
        return None

    def set(self, setting_key, setting_value):
        return setting_value

    @contextmanager
    def selection_transaction(self):
        yield

    def get_think_level(self, endpoint_id: str) -> str | None:
        return self.values.get(f"think:{endpoint_id}")

    def set_think_level(self, endpoint_id: str, value: str) -> None:
        self.values[f"think:{endpoint_id}"] = value



class _Invoker:
    def __init__(self) -> None:
        self.requests: list[LLMRequestIR] = []

    def invoke(self, endpoint, request, **kwargs):
        self.requests.append(request)
        response = LLMResponseIR(
            LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("ok"),)),
            LLMFinishReason.STOP,
        )
        return response, ()

    def invoke_updates(self, endpoint, request, **kwargs):
        self.requests.append(request)
        response = LLMResponseIR(
            LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("partial"),)),
            LLMFinishReason.STOP,
        )
        yield LLMResponseUpdate(response, LLMResponseDeltaKind.TEXT, text_delta="partial")
        raise RuntimeError("connection dropped")


class _ResponseHookFailingInvoker:
    def __init__(self) -> None:
        self.attempts = 0

    def invoke(self, endpoint, request, **kwargs):
        self.attempts += 1
        raise ProviderResponseHookError("DeepSeek DSML response is malformed")


class _StaleOnceInvoker:
    def __init__(self) -> None:
        self.attempts = 0

    def invoke(self, endpoint, request, **kwargs):
        _ = endpoint, request, kwargs
        self.attempts += 1
        if self.attempts == 1:
            raise LLMEndpointSpecStaleError("stale")
        return (
            LLMResponseIR(
                LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("fresh"),)),
                LLMFinishReason.STOP,
            ),
            (),
        )

    def invoke_updates(self, endpoint, request, **kwargs):
        _ = endpoint, request, kwargs
        self.attempts += 1
        if self.attempts == 1:
            raise LLMEndpointSpecStaleError("stale")
        response = LLMResponseIR(
            LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("fresh"),)),
            LLMFinishReason.STOP,
        )
        yield LLMResponseUpdate(response, LLMResponseDeltaKind.STATE)


class _SequenceInvoker:
    def __init__(self, responses: list[LLMResponseIR]) -> None:
        self.responses = list(responses)
        self.attempts = 0

    def invoke(self, endpoint, request, **kwargs):
        response = self.responses[self.attempts]
        self.attempts += 1
        return response, ()


class _StartedFailingShapeInvoker(ShapeEndpointInvoker):
    def __init__(self, *, wait_for_cancel: bool = False) -> None:
        super().__init__(credential_resolver=lambda _endpoint: "key")
        self.attempts = 0
        self.wait_for_cancel = wait_for_cancel
        self.control = None

    def invoke_updates(self, endpoint, request, *, timeout_seconds=180.0, stream_control=None, projection=None, native_sink=None, submission_sink=None):
        _ = endpoint, request, timeout_seconds
        self.attempts += 1
        self.control = stream_control
        assert stream_control is not None
        stream_control.touch_network()
        if self.wait_for_cancel:
            while not stream_control.cancelled:
                time.sleep(0.005)
            raise LLMStreamCancelledError("LLM stream cancelled: wall_timeout")
        raise RuntimeError("provider disconnected after response headers")
        yield  # pragma: no cover - keeps this an iterator


def _capture_turn_failure_signal(response: LLMResponseIR, *, final_replies=None):
    from pal.failure.presentation import render_failure_feedback_text
    from pal.failure.contracts import FailureUserFeedback
    class _FailingRuntime(NonStreamingLLM):
        projection_port = None
        def supports_streaming(self, request=None):
            return False

        async def respond(self, _request, *, on_submitted=None):
            return LLMGenerationResult(response=response)

    runtime = _FailingRuntime()
    request = _request()
    memory = MemoryService()
    memory.begin_l1_turn("turn-failure", user_message=request.messages[0])
    captured = []

    async def handle_failure(signal, **_kwargs):
        captured.append(signal)
        return SimpleNamespace(user_feedback=FailureUserFeedback(
            status="failed", summary="The request could not complete.", blocker=signal.primary_blocker,
            next_step="Restore the endpoint before retrying."))

    executor = TurnExecutor(
        build_context(port_registry=PortRegistry({"llm:llm": runtime, "memory:memory": memory})),
        AgentTurnRuntimeState(),
        SimpleNamespace(),
        build_canonical_prompt=lambda *args, **kwargs: None,
        debug_log_prompt=lambda *args, **kwargs: None,
        debug_log_outcome=lambda *args, **kwargs: None,
        debug_log_reply=lambda *args, **kwargs: None,
        build_llm_tool_contracts=lambda: [],
        handle_failure_async=handle_failure,
        render_failure_feedback_text=lambda feedback: render_failure_feedback_text(feedback),
        should_enter_failure_flow_for_tool_result=lambda _result: False,
    )
    executor.build_turn_prompt = lambda *args, **kwargs: request
    continuation = TurnContinuation(
        program=iter(()),
        correlation_id="turn-failure",
        budget_failure_feedback_text="",
        preferred_llm_endpoint_id="ep",
        preferred_llm_model_id="test-model",
        finalization_only=False,
        tool_observations=[],
        last_response_mode=None,
        turn_id="turn-failure",
    )

    result = asyncio.run(
        executor._handle_llm_request(
            LLMRequestEffect(assembly_context=PromptAssemblyContext()),
            continuation,
        )
    )
    if final_replies is not None:
        final_replies.append(result.payload.text)
    return captured[0]


def test_llm_failure_root_is_displayed_in_blocker_only():
    root = "ConnectionError: upstream unavailable"
    response = LLMResponseIR(LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR(root),)), LLMFinishReason.ERROR)
    replies = []
    _capture_turn_failure_signal(response, final_replies=replies)
    assert len(replies) == 1
    assert replies[0].count(root) == 1
    assert f"Blocker: {root}" in replies[0]
    assert "Next step: Restore the endpoint before retrying." in replies[0]


class LLMRuntimeIRTests(unittest.TestCase):
    def test_decode_failure_is_logged_and_classified_after_bounded_retries(self) -> None:
        class MalformedTransport:
            attempts = 0

            def frames(self, endpoint, request):
                self.attempts += 1
                yield _JSONFrame(0, {
                    "type": "response.created",
                    "response": {"id": "gen-test"},
                })
                yield _JSONFrame(1, {
                    "type": "response.output_item.done", "output_index": 0,
                    "item": {
                        "type": "function_call", "id": "item-1", "call_id": "call-1",
                        "name": "read", "arguments": '{"private_argument":"secret-value"',
                    },
                })

        for streaming in (False, True):
            with self.subTest(streaming=streaming):
                transport = MalformedTransport()
                endpoint = _endpoint()
                endpoint.wire_shape = "openai_response"
                runtime = LLMRuntime(
                    EndpointResolver(endpoints=(endpoint,)), _Settings(),
                    endpoint_invoker=ShapeEndpointInvoker(transport=transport),
                    config=RuntimeConfig(
                        runtime_root=Path(tempfile.mkdtemp()), llm_endpoint_retry_attempts=2,
                    ),
                )
                log_root = tempfile.TemporaryDirectory()
                self.addCleanup(log_root.cleanup)
                with patch.dict(os.environ, {"PAL_LOG_ROOT": log_root.name}), self.assertLogs("pal.llm.endpoint", level="WARNING") as captured:
                    if streaming:
                        async def consume():
                            return [update async for update in runtime.generate(_request())]
                        response = asyncio.run(consume())[-1].response
                    else:
                        response = runtime._generate_response(_request()).response
                self.assertEqual(transport.attempts, 2)
                self.assertEqual(response.finish_reason, LLMFinishReason.ERROR)
                self.assertEqual(response.message.metadata["failure_kind"], "decode_error")
                self.assertEqual(response.message.metadata["error_type"], "ShapeDecodeError")
                logs = "\n".join(captured.output)
                self.assertIn("tool read arguments contained invalid JSON", logs)
                self.assertIn("generation=gen-test", logs)
                self.assertIn("frames=2", logs)
                self.assertIn("response.output_item.done", logs)
                self.assertNotIn("secret-value", logs)
                self.assertNotIn("private_argument", logs)
                files = list(Path(log_root.name).glob("llm-decode-failures/*.json"))
                self.assertEqual(len(files), 2)
                for file in files:
                    evidence = json.loads(file.read_text())
                    self.assertTrue(evidence["complete_capture"])
                    self.assertEqual(evidence["provider_generation_id"], "gen-test")
                    self.assertIn("ShapeDecodeError", evidence["traceback"])
                    self.assertIn("secret-value", evidence["frames"][-1]["payload"]["item"]["arguments"])
                    self.assertEqual(file.stat().st_mode & 0o777, 0o600)

    def test_detached_stream_retirement_suppresses_task_failure(self) -> None:
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=_Invoker(),
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )

        async def retire_failed_task() -> None:
            async def fail() -> None:
                raise RuntimeError("detached stream failed")

            task = asyncio.create_task(fail())
            with self.assertRaises(RuntimeError):
                await task
            runtime._detached_stream_tasks.add(task)

            runtime._retire_detached_stream_task(task)

            self.assertNotIn(task, runtime._detached_stream_tasks)

        asyncio.run(retire_failed_task())

    def test_prepared_cache_replay_does_not_apply_model_hooks_twice(self) -> None:
        endpoint = _endpoint()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(endpoint,)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=_Invoker(),
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )
        runtime.model_hooks = ModelHookRegistry(
            {
                endpoint.model_id: ModelHook(
                    model_id=endpoint.model_id,
                    developer_instructions=("one model hook",),
                )
            }
        )
        runtime.model_adapters = runtime._bind_model_adapters(
            runtime.endpoint_resolver.endpoints, runtime.model_hooks, runtime.provider_response_hooks)
        prepared = runtime._compile_request(endpoint, _request()).request
        replay = replace(
            prepared,
            metadata={
                **dict(prepared.metadata),
                "model_hooks_already_applied": True,
            },
        )

        compiled = runtime._compile_request(endpoint, replay).request

        self.assertEqual(
            [
                message.text
                for message in compiled.messages
                if message.semantic_kind == "model_hook"
            ],
            ["one model hook"],
        )

    def test_turn_failure_feedback_preserves_kind_without_inventing_partial_output(self) -> None:
        response = LLMResponseIR(
            LLMMessageIR(
                MessageRole.ASSISTANT,
                (TextPartIR("LLM invocation failed: kind=rate_limit type=RuntimeError"),),
                metadata={
                    "failure_subsystem": "llm",
                    "failure_kind": "rate_limit",
                    "error_type": "RuntimeError",
                },
            ),
            LLMFinishReason.ERROR,
        )
        signal = _capture_turn_failure_signal(response)

        self.assertEqual(signal.failure_kind, "rate_limit")
        self.assertEqual(signal.primary_blocker, response.text)
        self.assertNotIn("partial output", signal.primary_blocker)

    def test_turn_failure_feedback_reports_explicit_partial_output_marker(self) -> None:
        response = LLMResponseIR(
            LLMMessageIR(
                MessageRole.ASSISTANT,
                (TextPartIR("Stream interrupted: upstream disconnected"),),
                metadata={
                    "failure_subsystem": "llm",
                    "failure_kind": "connection",
                    "error_type": "RuntimeError",
                    "partial_output_chars": 7,
                },
            ),
            LLMFinishReason.ERROR,
        )
        signal = _capture_turn_failure_signal(response)

        self.assertEqual(signal.failure_kind, "connection")
        self.assertEqual(signal.primary_blocker, response.text)

    def test_turn_database_failure_is_not_described_as_partial_llm_output(self) -> None:
        response = LLMResponseIR(
            LLMMessageIR(
                MessageRole.ASSISTANT,
                (TextPartIR("file is not a database"),),
                metadata={
                    "failure_subsystem": "persistence",
                    "failure_kind": "local_state",
                    "error_type": "DatabaseError",
                },
            ),
            LLMFinishReason.ERROR,
        )
        signal = _capture_turn_failure_signal(response)

        self.assertEqual(signal.component, "runtime_database")
        self.assertEqual(signal.failure_kind, "local_state")
        self.assertEqual(signal.primary_blocker, "file is not a database")
        self.assertNotIn("partial output", signal.primary_blocker)

    def test_local_database_failure_is_not_reported_as_provider_failure(self) -> None:
        class DatabaseFailingInvoker:
            def invoke(self, endpoint, request, **kwargs):
                _ = endpoint, request, kwargs
                raise sqlite3.DatabaseError("file is not a database")

        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=DatabaseFailingInvoker(),
            config=RuntimeConfig(
                runtime_root=Path(tempfile.mkdtemp()),
                llm_endpoint_retry_attempts=3,
            ),
        )

        result = runtime._generate_response(_request())

        self.assertEqual(result.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(
            result.response.message.metadata.get("failure_subsystem"),
            "persistence",
        )
        self.assertEqual(
            result.response.message.metadata.get("failure_kind"),
            "local_state",
        )

    def test_endpoint_resolution_database_failure_keeps_local_provenance(self) -> None:
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=_Invoker(),
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )

        with patch.object(
            runtime,
            "_enabled_endpoints",
            side_effect=sqlite3.DatabaseError("file is not a database"),
        ):
            generated = runtime._generate_response(_request())
            streamed = list(runtime._iter_stream_updates(_request()))

        self.assertEqual(
            generated.response.message.metadata.get("failure_subsystem"),
            "persistence",
        )
        self.assertEqual(
            streamed[-1].response.message.metadata.get("failure_subsystem"),
            "persistence",
        )

    def test_stale_endpoint_snapshot_refreshes_once_before_nonstream_invocation(self) -> None:
        invoker = _StaleOnceInvoker()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=invoker,
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )

        result = runtime._generate_response(_request())

        self.assertEqual(result.text, "fresh")
        self.assertEqual(invoker.attempts, 2)

    def test_stale_endpoint_snapshot_refreshes_once_before_stream_invocation(self) -> None:
        invoker = _StaleOnceInvoker()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=invoker,
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )

        updates = list(runtime._iter_stream_updates(_request()))

        self.assertEqual(updates[-1].response.text, "fresh")
        self.assertEqual(invoker.attempts, 2)

    def test_provider_started_error_is_never_retried_nonstream(self) -> None:
        class Invoker:
            attempts = 0

            def invoke(inner_self, endpoint, request, **kwargs):
                _ = endpoint, request, kwargs
                inner_self.attempts += 1
                raise LLMProviderStartedError("started")

        invoker = Invoker()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=invoker,
            config=RuntimeConfig(
                runtime_root=Path(tempfile.mkdtemp()),
                llm_endpoint_retry_attempts=3,
            ),
        )

        result = runtime._generate_response(_request())

        self.assertEqual(result.response.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(invoker.attempts, 1)

    def test_initial_and_recovery_passes_share_one_response_hook_registry(self) -> None:
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(provider="deepseek"),)),
            _Settings(),  # type: ignore[arg-type]
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )

        invoker = runtime.endpoint_invoker
        self.assertIsInstance(invoker, ShapeEndpointInvoker)
        self.assertIs(runtime.provider_response_hooks, invoker.response_hooks)

    def test_lowest_thinking_is_resolved_per_endpoint_without_setting_changes(self) -> None:
        first, second = _endpoint("first"), _endpoint("second")
        first.thinking_levels_blob = ["high", "low"]
        first.default_thinking_level = "high"
        second.thinking_levels_blob = ["high", "off", "low"]
        settings = _Settings()
        settings.values.update({"think:first": "high", "think:second": "high"})
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(first, second)), settings,
            endpoint_invoker=_Invoker(),
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )
        before = dict(settings.values)
        request = replace(_request(), policy=GenerationPolicyIR(
            max_output_tokens=4096, thinking_level="high", thinking_budget_tokens=2048,
            thinking_selection="lowest_supported",
        ))
        for endpoint, expected in ((first, "low"), (second, "off")):
            prepared = runtime._compile_request(endpoint, request)
            self.assertEqual(prepared.request.policy.thinking_level.value, expected)
            self.assertIsNone(prepared.request.policy.thinking_budget_tokens)
            self.assertEqual(prepared.request.policy.max_output_tokens, 1000)
        self.assertEqual(settings.values, before)
        self.assertEqual(runtime._compile_request(first, _request()).request.policy.thinking_level.value, "high")

    def test_lowest_thinking_stays_on_selected_endpoint_after_failure(self) -> None:
        class FallbackInvoker(_Invoker):
            def invoke(self, endpoint, request, **kwargs):
                if endpoint.endpoint_id == "first":
                    self.requests.append(request)
                    raise OSError("synthetic endpoint unavailable")
                return super().invoke(endpoint, request, **kwargs)

        first, second = _endpoint("first"), _endpoint("second")
        first.thinking_levels_blob = ["high", "low"]
        second.thinking_levels_blob = ["high", "off", "low"]
        invoker = FallbackInvoker()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(first, second)), _Settings("first"),
            endpoint_invoker=invoker,
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp()), llm_endpoint_retry_attempts=1),
        )
        request = replace(_request(), policy=GenerationPolicyIR(
            max_output_tokens=6144, thinking_selection="lowest_supported",
        ))
        advice = runtime._preflight_response(LLMPreflightRequest(request=request))
        result = runtime._generate_response(request)
        self.assertEqual(result.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual([r.policy.thinking_level.value for r in invoker.requests], ["low"])
        self.assertEqual(advice.reserved_output_tokens, invoker.requests[0].policy.max_output_tokens)

    def test_manual_budget_checks_actual_endpoint_cap_and_shape(self) -> None:
        from pal.llm.runtime import LLMRequestPreparationError
        endpoint = _endpoint()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(endpoint,)), _Settings(),
            endpoint_invoker=_Invoker(),
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )
        request = replace(_request(), policy=GenerationPolicyIR(
            max_output_tokens=4096, thinking_level="low", thinking_budget_tokens=1024,
        ))
        with self.assertRaises(LLMRequestPreparationError):
            runtime._compile_request(endpoint, request)
        endpoint.wire_shape = "anthropic_messages"
        with self.assertRaises(LLMRequestPreparationError):
            runtime._compile_request(endpoint, request)
        endpoint.max_output_tokens = 2048
        prepared = runtime._compile_request(endpoint, request)
        self.assertEqual(prepared.request.policy.thinking_budget_tokens, 1024)

    def test_thinking_snapshot_controls_actual_generation_until_next_turn(self) -> None:
        endpoint = _endpoint()
        invoker = _Invoker()
        runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint,)), _Settings(),
            endpoint_invoker=invoker, config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())))
        try:
            runtime.set_think_level("low")
            same_turn = replace(_request(), metadata=runtime.snapshot_turn_settings().to_payload())
            self.assertEqual(runtime._generate_response(same_turn).text, "ok")
            runtime.set_think_level("high")
            self.assertEqual(runtime._generate_response(same_turn).text, "ok")
            next_turn = replace(_request(), metadata=runtime.snapshot_turn_settings().to_payload())
            self.assertEqual(runtime._generate_response(next_turn).text, "ok")
            self.assertEqual([r.policy.thinking_level.value for r in invoker.requests],
                             ["low", "low", "high"])
            explicit = replace(same_turn, policy=replace(same_turn.policy, thinking_level="high"))
            self.assertEqual(runtime._compile_request(endpoint, explicit).request.policy.thinking_level.value, "high")
            lowest = replace(explicit, policy=replace(explicit.policy, thinking_selection="lowest_supported"))
            self.assertEqual(runtime._compile_request(endpoint, lowest).request.policy.thinking_level.value, "off")
        finally:
            runtime.close()

    def test_invalid_frozen_thinking_level_never_silently_uses_live_setting(self) -> None:
        from pal.llm.runtime import LLMRequestPreparationError
        endpoint = _endpoint()
        runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint,)), _Settings(),
            endpoint_invoker=_Invoker(), config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())))
        try:
            request = replace(_request(), metadata={"think_levels": {"ep": "not-supported"}})
            with self.assertRaisesRegex(LLMRequestPreparationError, "turn thinking_level"):
                runtime._compile_request(endpoint, request)
        finally:
            runtime.close()

    def test_db_thinking_enum_drives_request_without_provider_heuristics(self) -> None:
        invoker = _Invoker()
        settings = _Settings()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            settings,  # type: ignore[arg-type]
            endpoint_invoker=invoker,
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )
        result = runtime._generate_response(_request())
        self.assertEqual(result.text, "ok")
        self.assertEqual(invoker.requests[0].policy.thinking_level.value, "low")

    def test_stream_failure_after_semantic_delta_does_not_retry_or_fallback(self) -> None:
        invoker = _Invoker()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint("first"), _endpoint("second"))),
            _Settings("first"),  # type: ignore[arg-type]
            endpoint_invoker=invoker,
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp()), llm_endpoint_retry_attempts=3),
        )
        updates = list(runtime._iter_stream_updates(_request()))
        self.assertEqual(len(invoker.requests), 1)
        self.assertEqual(updates[0].text_delta, "partial")
        self.assertEqual(updates[-1].response.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(
            updates[-1].response.message.metadata.get("partial_output_chars"),
            len("partial"),
        )

    def test_stream_failure_after_provider_started_does_not_retry_or_fallback(self) -> None:
        invoker = _StartedFailingShapeInvoker()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint("first"), _endpoint("second"))),
            _Settings("first"),  # type: ignore[arg-type]
            endpoint_invoker=invoker,
            config=RuntimeConfig(
                runtime_root=Path(tempfile.mkdtemp()),
                llm_endpoint_retry_attempts=3,
            ),
        )

        updates = list(
            runtime._iter_stream_updates(
                _request(),
                stream_control=LLMStreamControl(),
            )
        )

        self.assertEqual(invoker.attempts, 1)
        self.assertEqual(updates[-1].response.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(updates[-1].response.message.metadata["failure_kind"], "unknown")
        self.assertIn("provider disconnected", updates[-1].response.text)
        self.assertNotIn(
            "partial_output_chars",
            updates[-1].response.message.metadata,
        )

    def test_stream_wall_timeout_cancels_without_retrying(self) -> None:
        invoker = _StartedFailingShapeInvoker(wait_for_cancel=True)
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint("first"), _endpoint("second"))),
            _Settings("first"),  # type: ignore[arg-type]
            endpoint_invoker=invoker,
            config=RuntimeConfig(
                runtime_root=Path(tempfile.mkdtemp()),
                llm_endpoint_retry_attempts=3,
                llm_stream_wall_timeout_seconds=0.05,
                llm_stream_cleanup_timeout_seconds=0.5,
            ),
        )

        async def collect():
            return [update async for update in runtime.generate(_request())]

        updates = asyncio.run(collect())

        self.assertEqual(invoker.attempts, 1)
        self.assertTrue(invoker.control.cancelled)
        self.assertEqual(updates[-1].response.finish_reason, LLMFinishReason.ERROR)

    def test_stream_consumer_cancellation_closes_worker_without_waiting_for_network_timeout(self) -> None:
        invoker = _StartedFailingShapeInvoker(wait_for_cancel=True)
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint("first"),)),
            _Settings("first"),  # type: ignore[arg-type]
            endpoint_invoker=invoker,
            config=RuntimeConfig(
                runtime_root=Path(tempfile.mkdtemp()),
                llm_endpoint_retry_attempts=3,
                llm_stream_wall_timeout_seconds=30.0,
                llm_stream_cleanup_timeout_seconds=0.5,
            ),
        )

        async def cancel_pending_stream() -> float:
            iterator = runtime.generate(_request()).__aiter__()
            pending = asyncio.create_task(anext(iterator))
            deadline = asyncio.get_running_loop().time() + 1.0
            while invoker.control is None:
                if asyncio.get_running_loop().time() >= deadline:
                    self.fail("stream worker did not start")
                await asyncio.sleep(0.005)
            started = asyncio.get_running_loop().time()
            pending.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await pending
            return asyncio.get_running_loop().time() - started

        elapsed = asyncio.run(cancel_pending_stream())

        self.assertTrue(invoker.control.cancelled)
        self.assertLess(elapsed, 0.75)

    def test_resident_stream_projects_waiting_status_without_adding_llm_output(self) -> None:
        response = LLMResponseIR(
            LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),)),
            LLMFinishReason.STOP,
        )

        class _SlowRuntime:
            last_endpoint_id = "ep"
            last_model_id = "test-model"

            async def generate(self, request, *, on_submitted=None):
                _ = request
                await asyncio.sleep(0.04)
                yield LLMResponseUpdate(
                    response,
                    LLMResponseDeltaKind.TEXT,
                    text_delta="done",
                )

        class _Output:
            def __init__(self) -> None:
                self.statuses: list[tuple[str, dict]] = []

            def supports_stream_delivery(self, binding):
                return False

            def queue_status(self, binding, kind, *, payload=None):
                _ = binding
                self.statuses.append((kind, dict(payload or {})))
                return "status"

        output = _Output()
        executor = object.__new__(TurnExecutor)
        executor._config = RuntimeConfig(
            llm_wait_status_seconds=(0.01, 0.02),
        )
        executor.context = SimpleNamespace(
            port_registry=PortRegistry({"agent_io:output": output}),
        )

        async def record_update(_continuation, _update):
            return None

        executor._handle_ir_stream_update = record_update
        continuation = SimpleNamespace(
            delivery_binding=object(),
            interrupted=False,
        )

        outcome = asyncio.run(
            executor.stream_llm_request_async(
                continuation,
                _SlowRuntime(),
                _request(),
            )
        )

        self.assertEqual(outcome.text, "done")
        self.assertEqual([kind for kind, _ in output.statuses], ["llm_waiting", "llm_waiting"])
        self.assertIn("elapsed", output.statuses[0][1]["text"])

    def test_preflight_operates_on_the_same_ir_request(self) -> None:
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=_Invoker(),
            config=RuntimeConfig(runtime_root=Path(tempfile.mkdtemp())),
        )
        advice = runtime._preflight_response(LLMPreflightRequest(request=_request("x" * 50_000)))
        self.assertEqual(str(advice.status), "compact_required")

    def test_preflight_measures_the_fully_hooked_request(self) -> None:
        runtime_root = Path(tempfile.mkdtemp())
        hook_root = runtime_root / "llm" / "models"
        hook_root.mkdir(parents=True)
        (hook_root / "test_model.py").write_text(
            """
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
MODEL_ID = "test-model"
def adjust_messages(messages):
    return (*messages, LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("x" * 40000),)))
""".strip(),
            encoding="utf-8",
        )
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=_Invoker(),
            config=RuntimeConfig(runtime_root=runtime_root),
        )

        advice = runtime._preflight_response(LLMPreflightRequest(request=_request("small")))

        self.assertEqual(str(advice.status), "compact_required")
        self.assertGreater(advice.breakdown["estimated_input_tokens"], 9_000)

    def test_provider_response_hook_error_is_bounded_and_not_a_success(self) -> None:
        invoker = _ResponseHookFailingInvoker()
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(_endpoint(),)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=invoker,  # type: ignore[arg-type]
            config=RuntimeConfig(
                runtime_root=Path(tempfile.mkdtemp()),
                llm_endpoint_retry_attempts=2,
            ),
        )

        result = runtime._generate_response(_request())

        self.assertEqual(invoker.attempts, 2)
        self.assertEqual(result.finish_reason, LLMFinishReason.ERROR)
        self.assertEqual(result.response.message.metadata["failure_kind"], "response_error")
        self.assertIn("DSML response is malformed", result.text)

    def test_output_recovery_adapts_dsml_at_the_raw_invoker_boundary(self) -> None:
        token = "｜DSML｜"
        first_text = (
            f"<{token}tool_calls>\n"
            f'<{token}invoke name="search_tools">\n'
            f'<{token}parameter name="query" string="true">deepseek'
        )
        second_text = (
            f" parser</{token}parameter>\n"
            f"</{token}invoke>\n"
            f"</{token}tool_calls>"
        )
        class RecoveryTransport:
            attempts = 0

            def frames(self, endpoint, request):
                self.attempts += 1
                yield _JSONFrame(0, {"choices": [{
                    "message": {"role": "assistant", "content": first_text if self.attempts == 1 else second_text},
                    "finish_reason": "length" if self.attempts == 1 else "stop",
                }]})

        transport = RecoveryTransport()
        invoker = ShapeEndpointInvoker(transport=transport)
        endpoint = _endpoint(provider="deepseek")
        endpoint.capabilities_blob = {
            "max_output_recovery": {
                "enabled": True,
                "upper_limit": 1_000,
                "max_continuations": 1,
            }
        }
        runtime = LLMRuntime(
            EndpointResolver(endpoints=(endpoint,)),
            _Settings(),  # type: ignore[arg-type]
            endpoint_invoker=invoker,  # type: ignore[arg-type]
            config=RuntimeConfig(
                runtime_root=Path(tempfile.mkdtemp()),
                llm_endpoint_retry_attempts=1,
                llm_max_output_recovery_attempts=1,
            ),
        )
        request = LLMRequestIR(
            messages=_request().messages,
            tools=(),
            policy=GenerationPolicyIR(max_output_tokens=1_000),
        )

        result = runtime._generate_response(request)

        self.assertEqual(transport.attempts, 2)
        self.assertEqual(result.finish_reason, LLMFinishReason.TOOL_CALLS)
        self.assertEqual(result.text, "")
        self.assertEqual(result.tool_calls[0].name, "search_tools")
        self.assertEqual(result.tool_calls[0].args, {"query": "deepseek parser"})


if __name__ == "__main__":
    unittest.main()


def test_concurrent_generation_progress_is_scoped_to_each_call():
    import threading

    endpoint = _endpoint()
    runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint,)), _Settings())
    barrier = threading.Barrier(2)
    shared_events = []
    runtime.event_sink = shared_events.append

    def _generate_response(request, **options):
        barrier.wait(timeout=5)
        runtime._emit("test_progress", endpoint=endpoint, scope=request.logical_scope_id)
        return LLMGenerationResult(response=LLMResponseIR(
            message=LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),)),
            finish_reason=LLMFinishReason.STOP,
        ))

    def updates(request, **options):
        result = _generate_response(request, **options)
        from pal.llm.ir import LLMResponseUpdate, LLMResponseDeltaKind
        yield LLMResponseUpdate(result.response, delta_kind=LLMResponseDeltaKind.STATE)
    runtime._iter_stream_updates = updates
    first, second = [], []

    async def scenario():
        await asyncio.gather(
            collect_generation(runtime.generate(replace(_request(), logical_scope_id="first"), on_event=first.append)),
            collect_generation(runtime.generate(replace(_request(), logical_scope_id="second"), on_event=second.append)),
        )
        await asyncio.sleep(0)

    asyncio.run(scenario())
    assert [event["scope"] for event in first] == ["first"]
    assert [event["scope"] for event in second] == ["second"]
    assert shared_events == []
    runtime._emit("after_calls", endpoint=endpoint)
    assert [event["phase"] for event in shared_events] == ["after_calls"]


def test_cancelled_generation_stops_progress_delivery():
    import threading

    endpoint = _endpoint()
    runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint,)), _Settings())
    release = threading.Event()
    events = []

    async def scenario():
        started = asyncio.Event()
        loop = asyncio.get_running_loop()

        def _generate_response(request, **options):
            loop.call_soon_threadsafe(started.set)
            assert release.wait(timeout=5)
            runtime._emit("late_progress", endpoint=endpoint)
            return LLMGenerationResult(response=LLMResponseIR(
                message=LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),)),
                finish_reason=LLMFinishReason.STOP,
            ))

        def updates(request, **options):
            result = _generate_response(request, **options)
            from pal.llm.ir import LLMResponseUpdate, LLMResponseDeltaKind
            yield LLMResponseUpdate(result.response, delta_kind=LLMResponseDeltaKind.STATE)
        runtime._iter_stream_updates = updates
        task = asyncio.create_task(collect_generation(runtime.generate(_request(), on_event=events.append)))
        await asyncio.wait_for(started.wait(), timeout=5)
        task.cancel()
        release.set()
        try:
            await task
        except asyncio.CancelledError:
            pass
        finally:
            release.set()
        await loop.shutdown_default_executor()
        await asyncio.sleep(0)

    asyncio.run(scenario())
    assert events == []
