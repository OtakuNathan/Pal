from __future__ import annotations
from tests.llm_fakes import NonStreamingLLM
from tests.core_factory import build_core

from pal.shared.tool_protocol import ToolCallIR, new_tool_call

import asyncio
import json
import unittest
from unittest.mock import patch

from tests.legacy_host.runtime import PalCore
from tests.legacy_host.capabilities import register_with_core as register_core_with_core
from pal.failure.presentation import _render_failure_primary_input
from pal.execution import CapabilityResult
from pal.execution.tool_facade import EmptyToolInput, StructuredToolOutput, ToolGuidance
from pal.execution.tool_semantics import DIRECT_NONE
from pal.failure import (
    FAILURE_VERIFICATION_FAILED,
    FailureDraft,
    FailureRuntime,
    FailureSignal,
    register_with_core as register_failure_with_core,
)
from pal.failure.handler import FailureEventHandler
from pal.foundation import EventEnvelope
from pal.llm import generation_result_from_values
from pal.llm.ir import WireShape
from pal.llm.prompt_cache import PromptCacheCoordinator, PromptCacheDialect
from pal.llm.shapes.base import ShapeContext
from pal.llm.shapes.openai_response import OpenAIResponseCodec
from pal.shared import EventKind, RuntimeStatus, SourceKind
from pal.shared.json_values import thaw_json
from tests.capability_fixture import mount_test_capability


class _RecordingFailureLLM(NonStreamingLLM):
    def __init__(self) -> None:
        self.requests = []

    async def respond(self, request):
        self.requests.append(request)
        return generation_result_from_values(
            text=json.dumps(
                {
                    "verification_status": "failed",
                    "reason": "not recovered",
                    "why_blocked": "no safe recovery capability was available",
                    "current_blocker": "runtime blocker remains",
                    "recommended_next_step": "surface the original tool failure",
                }
            )
        )


class _ToolLoopFailureLLM(NonStreamingLLM):
    def __init__(self) -> None:
        self.requests = []

    async def respond(self, request):
        self.requests.append(request)
        if len(self.requests) == 1:
            return generation_result_from_values(
                text="",
                tool_calls=[new_tool_call(name="safe_probe", args={}, call_id="call_safe_probe")],
                finish_reason="tool_calls",
            )
        return generation_result_from_values(
            text=json.dumps(
                {
                    "verification_status": "failed",
                    "reason": "probe did not recover the runtime",
                    "why_blocked": "safe-mode probe was diagnostic only",
                    "current_blocker": "runtime blocker remains",
                    "recommended_next_step": "surface diagnostic evidence",
                }
            )
        )


class _ExplodingFailureLLM(NonStreamingLLM):
    def __init__(self) -> None:
        self.requests = []

    async def respond(self, request):
        self.requests.append(request)
        raise RuntimeError("safe-mode llm down")


class _RecordingFailureCore:
    def __init__(self) -> None:
        self.calls = []

    async def handle_failure_async(self, *args, **kwargs):
        self.calls.append((args, kwargs))


def _exploding_failure_program(draft, *, allowed_tools):
    _ = (draft, allowed_tools)
    raise RuntimeError("failure program broke")
    yield


def _unknown_effect_failure_program(draft, *, allowed_tools):
    _ = (draft, allowed_tools)
    yield object()


def _core_with_failure_runtime() -> PalCore:
    core = build_core()
    register_core_with_core(core)
    register_failure_with_core(core, FailureRuntime())
    return core


class FailureFlowTests(unittest.TestCase):
    def test_decode_failure_recommends_diagnostics_without_credential_repair(self) -> None:
        core = _core_with_failure_runtime()
        llm = _RecordingFailureLLM()
        core.context.port_registry["llm:llm"] = llm
        result = asyncio.run(core.handle_failure_async(
            FailureSignal(
                subsystem="llm", component="openrouter-gpt-6.1-sol",
                failure_kind="decode_error", severity="high",
                primary_blocker="ShapeDecodeError (decode_error)",
            ),
            origin="llm_request",
        ))
        self.assertEqual(llm.requests, [])
        self.assertIn("service logs", result.user_feedback.next_step)
        self.assertNotIn("credential", result.user_feedback.next_step)
        self.assertNotIn("fallback was exhausted", result.verification.reason)

    def test_native_submitted_protocol_failure_preserves_extent_and_guidance(self) -> None:
        from pal.llm.native_model_service import FailureKind, NativeFailure, NativeModelError, SubmissionExtent
        from pal.llm.runtime import _failure_metadata, _retryable_error_kind

        failure = NativeModelError(NativeFailure(
            FailureKind.PROTOCOL, SubmissionExtent.SUBMITTED, "invalid responses message phase",
        ))
        metadata = _failure_metadata(failure)
        self.assertEqual(metadata["failure_kind"], "provider_started")
        self.assertFalse(_retryable_error_kind(metadata["failure_kind"]))
        self.assertEqual(metadata["failure_evidence"]["native_submission_extent"], "submitted")

        core = _core_with_failure_runtime()
        llm = _RecordingFailureLLM()
        core.context.port_registry["llm:llm"] = llm
        result = asyncio.run(core.handle_failure_async(
            FailureSignal(
                subsystem="llm", component="openai-gpt-6.2-sol", severity="high",
                failure_kind=metadata["failure_kind"],
                primary_blocker="invalid responses message phase",
                evidence=metadata["failure_evidence"],
            ),
            origin="llm_request",
        ))
        self.assertEqual(llm.requests, [])
        self.assertIn("native LLM decode diagnostic", result.user_feedback.next_step)
        self.assertIn("Do not automatically resend", result.user_feedback.next_step)
        self.assertNotIn("credential", result.user_feedback.next_step)

    def test_expected_lifecycle_delivery_failure_does_not_enter_safe_mode(self) -> None:
        core = _RecordingFailureCore()
        handler = FailureEventHandler(core=core)

        asyncio.run(
            handler.handle(
                EventEnvelope(
                    event_kind=EventKind.REPLY_FAILED,
                    source_kind=SourceKind.CHANNEL,
                    payload={
                        "reply_id": "reply-during-reload",
                        "endpoint_id": "avatar-main",
                        "reason": "provider generation changed",
                        "reason_code": "provider_generation_changed",
                        "expected_lifecycle": True,
                    },
                ),
                context=None,
            )
        )

        self.assertFalse(core.calls)

    def test_persistence_failure_stops_without_invoking_safe_mode_llm(self) -> None:
        core = _core_with_failure_runtime()
        llm = _RecordingFailureLLM()
        core.context.port_registry["llm:llm"] = llm

        result = asyncio.run(
            core.handle_failure_async(
                FailureSignal(
                    subsystem="persistence",
                    component="runtime_database",
                    failure_kind="local_state",
                    severity="high",
                    primary_blocker="file is not a database",
                    evidence={"error_type": "DatabaseError"},
                ),
                origin="llm_request",
            )
        )

        self.assertEqual(result.verification.status, FAILURE_VERIFICATION_FAILED)
        self.assertEqual(llm.requests, [])
        self.assertEqual(result.user_feedback.blocker, "file is not a database")
        self.assertIn("back up the runtime database", result.user_feedback.next_step)

    def test_failure_flow_uses_isolated_safe_mode_prompt(self) -> None:
        core = _core_with_failure_runtime()
        llm = _RecordingFailureLLM()
        core.context.port_registry["llm:llm"] = llm

        asyncio.run(
            core.handle_failure_async(
                FailureSignal(
                    subsystem="execution",
                    component="run_shell",
                    failure_kind="capability_failure",
                    severity="medium",
                    primary_blocker="tool execution failed: TimeoutExpired",
                    evidence={"tool_name": "run_shell", "error": "TimeoutExpired"},
                ),
                origin="op_tool_call",
                conversation_context={"user_text": "SECRET USER REQUEST"},
            )
        )

        self.assertEqual(len(llm.requests), 1)
        request = llm.requests[0]
        system_text = request.messages[0].text
        user_text = request.messages[1].text

        self.assertIn("Pal Safe Mode", system_text)
        self.assertNotIn("<identity>", system_text)
        self.assertNotIn("<runtime_overlay>", system_text)
        self.assertNotIn("bounded self-healing inside PalCore", system_text)
        self.assertIn("run_shell", user_text)
        self.assertIn("TimeoutExpired", user_text)
        self.assertNotIn("SECRET USER REQUEST", user_text)
        self.assertEqual(request.metadata.get("prompt_profile"), "safe_mode")
        self.assertEqual(request.metadata.get("purpose"), "failure_flow")
        self.assertEqual(request.metadata.get("timeout_seconds"), 45.0)
        self.assertTrue(request.logical_scope_id.startswith("pal:safe_mode:"))
        self.assertEqual(
            request.metadata.get("prompt_cache_scope_id"),
            request.logical_scope_id,
        )
        context = ShapeContext(
            wire_shape=WireShape.OPENAI_RESPONSE,
            endpoint_id="openrouter",
            model_id="openai/gpt-5.6-luna",
            provider_id="OpenRouter",
            base_url="https://openrouter.ai/api/v1",
            capabilities={"prompt_cache": {"mode": "explicit"}},
        )
        coordinator = PromptCacheCoordinator()
        plan = coordinator.plan(request, context)
        encoded = coordinator.inject(OpenAIResponseCodec().encode(request, context), plan)

        self.assertEqual(plan.dialect, PromptCacheDialect.OPENROUTER_OPENAI_EXPLICIT)
        self.assertEqual(plan.breakpoints, ())
        self.assertEqual(
            encoded.extra_body["session_id"],
            encoded.extra_body["prompt_cache_key"],
        )
        self.assertEqual(
            encoded.extra_body["prompt_cache_options"],
            {"mode": "explicit", "ttl": "30m"},
        )
        self.assertNotIn(
            "prompt_cache_breakpoint",
            json.dumps(thaw_json(encoded.payload), ensure_ascii=False),
        )

    def test_failure_flows_use_distinct_safe_mode_cache_scopes(self) -> None:
        core = _core_with_failure_runtime()
        llm = _RecordingFailureLLM()
        core.context.port_registry["llm:llm"] = llm
        signal = FailureSignal(
            subsystem="execution",
            component="run_shell",
            failure_kind="capability_failure",
            severity="medium",
            primary_blocker="tool execution failed: TimeoutExpired",
            evidence={"tool_name": "run_shell"},
        )

        asyncio.run(core.handle_failure_async(signal, origin="op_tool_call"))
        asyncio.run(core.handle_failure_async(signal, origin="op_tool_call"))

        self.assertEqual(len(llm.requests), 2)
        scopes = {request.logical_scope_id for request in llm.requests}
        self.assertEqual(len(scopes), 2)
        self.assertNotIn("default", scopes)
        self.assertNotIn("pal:resident", scopes)

    def test_socket_session_closed_reply_failure_is_ephemeral(self) -> None:
        core = _RecordingFailureCore()
        handler = FailureEventHandler(core=core)

        asyncio.run(
            handler.handle(
                EventEnvelope(
                    event_kind=EventKind.REPLY_FAILED,
                    source_kind=SourceKind.CHANNEL,
                    payload={
                        "reply_id": "reply-1",
                        "endpoint_id": "sock-1",
                        "reason": "socket session is closed",
                        "permanent": True,
                    },
                ),
                context=None,
            )
        )

        self.assertEqual(core.calls, [])

    def test_socket_session_failure_uses_channel_kind_not_endpoint_name(self) -> None:
        core = _RecordingFailureCore()
        handler = FailureEventHandler(core=core)

        asyncio.run(
            handler.handle(
                EventEnvelope(
                    event_kind=EventKind.REPLY_FAILED,
                    source_kind=SourceKind.CHANNEL,
                    payload={
                        "reply_id": "reply-1",
                        "endpoint_id": "desktop_avatar",
                        "channel_kind": "websocket_bridge",
                        "reason": "socket session is closed",
                        "permanent": False,
                    },
                ),
                context=None,
            )
        )

        self.assertEqual(core.calls, [])

    def test_non_socket_reply_failure_still_enters_failure_flow(self) -> None:
        core = _RecordingFailureCore()
        handler = FailureEventHandler(core=core)

        asyncio.run(
            handler.handle(
                EventEnvelope(
                    event_kind=EventKind.REPLY_FAILED,
                    source_kind=SourceKind.CHANNEL,
                    payload={
                        "reply_id": "reply-1",
                        "endpoint_id": "tg-1",
                        "reason": "telegram application not running",
                    },
                ),
                context=None,
            )
        )

        self.assertEqual(len(core.calls), 1)

    def test_duplicate_delivery_failures_share_one_failure_flow(self) -> None:
        core = _RecordingFailureCore()
        handler = FailureEventHandler(core=core, duplicate_window_seconds=60.0)
        event = EventEnvelope(
            event_kind=EventKind.REPLY_FAILED,
            source_kind=SourceKind.CHANNEL,
            payload={
                "reply_id": "reply-1",
                "endpoint_id": "tg-1",
                "reason": "adapter_unavailable",
            },
        )

        asyncio.run(handler.handle(event, context=None))
        asyncio.run(
            handler.handle(
                EventEnvelope(
                    event_kind=EventKind.REPLY_FAILED,
                    source_kind=SourceKind.CHANNEL,
                    payload={**event.payload, "reply_id": "reply-2"},
                ),
                context=None,
            )
        )

        self.assertEqual(len(core.calls), 1)

    def test_delivery_failure_flow_can_retry_at_cooldown_boundary(self) -> None:
        handler = FailureEventHandler(
            core=_RecordingFailureCore(),
            duplicate_window_seconds=60.0,
        )
        payload = {
            "reply_id": "reply-1",
            "endpoint_id": "tg-1",
            "reason": "adapter_unavailable",
        }

        with patch(
            "pal.failure.handler.time.monotonic",
            side_effect=(0.0, 60.0),
        ):
            first_duplicate = handler._is_duplicate_delivery_failure(payload)
            boundary_duplicate = handler._is_duplicate_delivery_failure(payload)

        self.assertFalse(first_duplicate)
        self.assertFalse(boundary_duplicate)

    def test_failure_flow_llm_exception_returns_failed_verification(self) -> None:
        core = _core_with_failure_runtime()
        llm = _ExplodingFailureLLM()
        core.context.port_registry["llm:llm"] = llm

        result = asyncio.run(
            core.handle_failure_async(
                FailureSignal(
                    subsystem="execution",
                    component="run_shell",
                    failure_kind="capability_failure",
                    severity="medium",
                    primary_blocker="tool execution failed: TimeoutExpired",
                    evidence={"tool_name": "run_shell"},
                ),
                origin="op_tool_call",
                conversation_context={"user_text": "SECRET USER REQUEST"},
            )
        )

        self.assertEqual(result.verification.status, FAILURE_VERIFICATION_FAILED)
        self.assertIn("Failure safe-mode LLM request failed", result.verification.reason)
        self.assertEqual(len(llm.requests), 1)
        request = llm.requests[0]
        self.assertEqual(request.metadata.get("prompt_profile"), "safe_mode")
        self.assertIn("Pal Safe Mode", request.messages[0].text)
        self.assertNotIn("SECRET USER REQUEST", request.messages[1].text)

    def test_failure_flow_outer_guard_catches_orchestration_exception(self) -> None:
        core = _core_with_failure_runtime()

        async def explode(draft, *, allowed_tools):
            _ = (draft, allowed_tools)
            raise RuntimeError("safe-mode orchestration broke")

        core.failure_recovery.current._run_failure_flow_async = explode

        result = asyncio.run(
            core.handle_failure_async(
                FailureSignal(
                    subsystem="execution",
                    component="run_shell",
                    failure_kind="capability_failure",
                    severity="medium",
                    primary_blocker="tool execution failed: TimeoutExpired",
                    evidence={"tool_name": "run_shell"},
                ),
                origin="op_tool_call",
            )
        )

        self.assertEqual(result.verification.status, FAILURE_VERIFICATION_FAILED)
        self.assertIn("Failure safe-mode flow crashed during orchestration", result.verification.reason)
        self.assertIsNotNone(result.report)

    def test_failure_flow_program_exception_returns_failed_verification(self) -> None:
        core = _core_with_failure_runtime()
        core.context.port_registry["llm:llm"] = _RecordingFailureLLM()
        draft = core.failure_recovery.current.runtime.begin_draft(
            FailureSignal(
                subsystem="execution",
                component="run_shell",
                failure_kind="capability_failure",
                severity="medium",
                primary_blocker="tool execution failed: TimeoutExpired",
                evidence={"tool_name": "run_shell"},
            )
        )

        with patch("pal.failure.recovery.failure_turn_program", side_effect=_exploding_failure_program):
            outcome = asyncio.run(core.failure_recovery.current._run_failure_flow_async(draft, allowed_tools=[]))

        self.assertEqual(outcome.verification.status, FAILURE_VERIFICATION_FAILED)
        self.assertIn("Failure safe-mode flow crashed during program", outcome.verification.reason)

    def test_failure_flow_unknown_effect_returns_failed_verification(self) -> None:
        core = _core_with_failure_runtime()
        core.context.port_registry["llm:llm"] = _RecordingFailureLLM()
        draft = core.failure_recovery.current.runtime.begin_draft(
            FailureSignal(
                subsystem="execution",
                component="run_shell",
                failure_kind="capability_failure",
                severity="medium",
                primary_blocker="tool execution failed: TimeoutExpired",
                evidence={"tool_name": "run_shell"},
            )
        )

        with patch("pal.failure.recovery.failure_turn_program", side_effect=_unknown_effect_failure_program):
            outcome = asyncio.run(core.failure_recovery.current._run_failure_flow_async(draft, allowed_tools=[]))

        self.assertEqual(outcome.verification.status, FAILURE_VERIFICATION_FAILED)
        self.assertIn("Failure flow yielded unsupported effect: object", outcome.verification.reason)

    def test_failure_flow_tool_loop_stays_inside_safe_mode_projection(self) -> None:
        core = _core_with_failure_runtime()
        llm = _ToolLoopFailureLLM()
        core.context.port_registry["llm:llm"] = llm

        def safe_probe(value: EmptyToolInput):
            _ = value
            return CapabilityResult(
                status=RuntimeStatus.OK,
                text="capability definition",
                llm_text="capability definition",
                structured={
                    "capability": {
                        "name": "run_shell",
                        "description": "very long shell tool description",
                        "input_schema": {
                            "type": "object",
                            "properties": {
                                "cmd": {
                                    "type": "string",
                                    "description": "complete input constraint",
                                }
                            },
                        },
                        "required_params": ["cmd"],
                    }
                },
            )

        mount_test_capability(
            core.context.execution_runtime,
                alias="safe_probe",
                canonical_path="op_test_safe_probe",
                family="failure_test",
                source="test",
                InputModel=EmptyToolInput,
                OutputModel=StructuredToolOutput,
                guidance=ToolGuidance(
                    purpose="Inspect a deterministic safe-mode probe.",
                    use_when="the failure flow needs a side-effect-free diagnostic",
                    do_not_use_when="the runtime is not in this failure-flow test",
                    failure_next_steps="surface the diagnostic failure",
                ),
                execution=DIRECT_NONE,
                handler=safe_probe,
        )
        draft = core.failure_recovery.current.runtime.begin_draft(
            FailureSignal(
                subsystem="execution",
                component="run_shell",
                failure_kind="capability_failure",
                severity="medium",
                primary_blocker="tool execution failed: TimeoutExpired",
                evidence={"tool_name": "run_shell"},
            )
        )

        asyncio.run(
            core.failure_recovery.current._run_failure_flow_async(
                draft,
                allowed_tools=[
                    {
                        "type": "function",
                        "function": {
                            "name": "safe_probe",
                            "description": "safe mode diagnostic probe",
                            "parameters": {"type": "object", "properties": {}},
                        },
                    }
                ],
            )
        )

        self.assertEqual(len(llm.requests), 3)
        scopes = {request.logical_scope_id for request in llm.requests}
        self.assertEqual(len(scopes), 1)
        self.assertTrue(next(iter(scopes)).startswith("pal:safe_mode:"))
        for request in llm.requests:
            self.assertEqual(request.metadata.get("prompt_profile"), "safe_mode")
            self.assertIn("Pal Safe Mode", request.messages[0].text)
            self.assertNotIn("<identity>", request.messages[0].text)
            self.assertNotIn("<runtime_overlay>", request.messages[0].text)
            rendered = json.dumps([message.text for message in request.messages], ensure_ascii=False)
            if request is not llm.requests[0]:
                self.assertIn("input_schema", rendered)
                self.assertIn("complete input constraint", rendered)

        verify_request = llm.requests[1]
        self.assertEqual(verify_request.tools, ())

        verify_payload = verify_request.messages[1].text
        self.assertIn('"capability":', verify_payload)
        self.assertIn('"name": "run_shell"', verify_payload)
        maintain_payload = llm.requests[2].messages[1].text
        self.assertIn('"stage": "maintain"', maintain_payload)
        self.assertIn('"capability":', maintain_payload)
        self.assertIn('"name": "run_shell"', maintain_payload)
        self.assertEqual(draft.attempted_actions, ["safe_probe"])

    def test_failure_packet_projects_maintenance_outcomes_for_llm(self) -> None:
        draft = FailureDraft(
            subsystem="execution",
            component="run_shell",
            failure_kind="capability_failure",
            severity="medium",
            primary_blocker="tool execution failed: TimeoutExpired",
            maintenance_outcomes=[
                {
                    "action_name": "man_tool",
                    "status": "ok",
                    "ok": True,
                    "text": "capability definition",
                    "structured": {
                        "capability": {
                            "name": "run_shell",
                            "description": "very long shell tool description",
                            "input_schema": {
                                "type": "object",
                                "properties": {
                                    "cmd": {
                                        "type": "string",
                                        "description": "complete input constraint",
                                    }
                                },
                            },
                            "required_params": ["cmd"],
                        }
                    },
                },
                {
                    "action_name": "module_exec_tools",
                    "status": "ok",
                    "ok": True,
                    "text": "execution tools",
                    "structured": {"tools": [{"name": f"tool_{index}", "description": "large"} for index in range(30)]},
                },
            ],
        )

        payload = json.loads(
            _render_failure_primary_input(
                draft,
                allowed_tools=[],
                observations=[],
                stage="verify",
            )
        )

        rendered = json.dumps(payload, ensure_ascii=False)
        self.assertIn('"capability":', rendered)
        self.assertIn('"name": "run_shell"', rendered)
        self.assertIn('"tools":', rendered)
        self.assertEqual(len(payload["failure"]["maintenance_outcomes"][1]["structured_summary"]["tools"]), 30)
        self.assertIn("input_schema", rendered)
        self.assertIn("complete input constraint", rendered)
        self.assertIn("very long shell tool description", rendered)


if __name__ == "__main__":
    unittest.main()
