from __future__ import annotations
from tests.core_factory import build_core

from tests.llm_fakes import NonStreamingLLM

from pal.shared.tool_protocol import ToolCallIR, ToolResultIR, new_tool_call

import asyncio
import json
import os
import tempfile
import unittest
from collections import deque
from dataclasses import dataclass, field
from datetime import datetime, timezone
from contextlib import contextmanager
from pal.llm.portable_settings import PortableSettingsSnapshots
from pathlib import Path
from unittest.mock import patch

from pal.channel import ChannelRuntime, register_with_core as register_channel_with_core
from pal.channel.ingress import ChannelIngressCompiler
from pal.channel.channel_endpoint_queue_base import ChannelEndpointQueueBase
from pal.channel.contracts import ChannelEnvelope, EndpointConfig, ResponseHandle
from pal.channel.runtime import ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES
from pal.control import (
    ControlAction,
    ControlCommandSpec,
    ControlDelivery,
    ControlEvent,
    ControlEventHandler,
    ControlPlane,
    ControlRoute,
    InteractionButtonSpec,
    InteractionMessageSpec,
    InteractionResult,
    derive_control_scope_key,
    register_with_core as register_control_with_core,
    route_from_channel_envelope,
)
from tests.runtime_channel_providers import telegram_endpoint_module


TelegramChannelEndpoint = telegram_endpoint_module().TelegramChannelEndpoint
from pal.control import interactions as control_interactions
from tests.legacy_host import llm_control_presentation as model_interactions
from tests.legacy_host import control_presentation as core_interactions
from tests.control_factory import build_control_plane, replace_llm
from pal.core.turns import L1CommitPayload, TurnContinuation, TurnOutcome
from tests.legacy_host.runtime import PalCore
from tests.legacy_host.capabilities import register_with_core as register_core_with_core
from pal.core.contracts import PendingControlRequest
from pal.core.runtime_config import RuntimeConfig
from pal.core.turns import ToolObservation
from tests.legacy_host.turn_programs import channel_turn_program
from pal.execution import CapabilityResult
from pal.foundation import EventEnvelope
from pal.llm.contracts import generation_result_from_values, request_ir_from_prompt
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.memory import L1MessageKind, L1TranscriptMessage, MemoryService, register_with_core as register_memory_with_core
from pal.memory.turn_ir import L1TurnProtocolError, L1TurnState
from pal.shared import ChannelStreamUpdate, EventKind, PromptAssemblyContext, RuntimeStatus, SourceKind, TurnDeliveryBinding


class _StubEndpoint(ChannelEndpointQueueBase):
    def normalize_raw(self, payload):
        return dict(payload or {})

    def send_reply(self, response_handle: ResponseHandle, text: str) -> None:
        if not hasattr(self, "sent_replies"):
            self.sent_replies = []
        self.sent_replies.append((str(text), dict(response_handle.reply_target)))

    def send_status(self, response_handle: ResponseHandle, kind: str, payload: dict[str, object]) -> None:
        if not hasattr(self, "sent_statuses"):
            self.sent_statuses = []
        self.sent_statuses.append((str(kind), dict(payload), dict(response_handle.reply_target)))
        super().send_status(response_handle, kind, payload)

    def inspect_health(self) -> dict[str, object]:
        return {"healthy": True}

    def inspect_auth_state(self) -> dict[str, object]:
        return {"authorized": True}


@dataclass
class _FakeSettingsRepository(PortableSettingsSnapshots):
    think_levels: dict[str, str] = field(default_factory=lambda: {"stub": "balanced"})
    active_llm_endpoint_id: str | None = "stub"

    def get(self, key):
        return None

    def set(self, key, value):
        return value

    @contextmanager
    def selection_transaction(self):
        yield

    def get_think_level(self, endpoint_id: str) -> str | None:
        return self.think_levels.get(endpoint_id)

    def set_think_level(self, endpoint_id: str, think_level: str) -> None:
        self.think_levels[endpoint_id] = str(think_level)

    def get_active_llm_endpoint_id(self) -> str | None:
        return self.active_llm_endpoint_id

    def set_active_llm_endpoint_id(self, endpoint_id: str) -> None:
        self.active_llm_endpoint_id = str(endpoint_id).strip()


@dataclass(frozen=True)
class _FakeLLMEndpoint:
    endpoint_id: str
    model_id: str
    base_url: str = "https://example.test/v1"
    auth_kind: str = "api_key_ref"
    credential_ref: str = "TEST_API_KEY"
    capabilities_blob: object = None
    supports_tools: bool = True
    supports_streaming: bool = True
    supports_vision: bool = False
    display_name: str = ""
    provider: str = "test"
    wire_shape: str = "openai_completion"
    thinking_levels_blob: tuple[str, ...] = ("off",)
    default_thinking_level: str = "off"
    context_window: int | None = 1000
    max_output_tokens: int | None = 256
    priority: int = 0


@dataclass
class _FakeEndpointResolver:
    endpoints: tuple[_FakeLLMEndpoint, ...] = (
        _FakeLLMEndpoint(endpoint_id="stub", model_id="stub-model", display_name="Stub LLM"),
        _FakeLLMEndpoint(endpoint_id="backup", model_id="backup-model", display_name="Backup LLM"),
    )

    def enabled(
        self,
        *,
        preferred_endpoint_id: str | None = None,
        fallback_endpoint_id: str | None = None,
        include_remaining: bool = True,
    ) -> list[_FakeLLMEndpoint]:
        preferred = str(preferred_endpoint_id or "").strip()
        fallback = str(fallback_endpoint_id or "").strip()
        if not preferred and not fallback:
            return list(self.endpoints) if include_remaining else list(self.endpoints[:1])
        ordered: list[_FakeLLMEndpoint] = []
        seen: set[str] = set()
        for endpoint_id in (preferred, fallback):
            if not endpoint_id or endpoint_id in seen:
                continue
            match = next((item for item in self.endpoints if item.endpoint_id == endpoint_id), None)
            if match is None:
                continue
            ordered.append(match)
            seen.add(endpoint_id)
        if include_remaining:
            ordered.extend(item for item in self.endpoints if item.endpoint_id not in seen)
        return ordered

    def primary(self, *, preferred_endpoint_id: str | None = None, fallback_endpoint_id: str | None = None) -> _FakeLLMEndpoint | None:
        enabled = self.enabled(preferred_endpoint_id=preferred_endpoint_id, fallback_endpoint_id=fallback_endpoint_id)
        return enabled[0] if enabled else None


@dataclass
class _FakeLLMRuntime(NonStreamingLLM):
    settings_repository: _FakeSettingsRepository
    think_level: str = "balanced"
    endpoint_resolver: _FakeEndpointResolver = field(default_factory=_FakeEndpointResolver)
    active_endpoint_id: str | None = "stub"
    refresh_payload: dict[str, object] | None = None
    refresh_calls: int = 0

    def close(self) -> None:
        pass

    def user_selected(self, endpoint_id: str) -> bool:
        return False

    def refresh_runtime_settings(self) -> None:
        configured_active = self.settings_repository.get_active_llm_endpoint_id()
        endpoint_ids = {endpoint.endpoint_id for endpoint in self.endpoint_resolver.endpoints}
        self.active_endpoint_id = configured_active if configured_active in endpoint_ids else None
        self.think_level = (
            self.settings_repository.get_think_level(self.active_endpoint_id)
            if self.active_endpoint_id is not None
            else ""
        ) or "balanced"

    def thinking_status(self, endpoint_id: str | None = None) -> dict[str, object]:
        selected_endpoint_id = endpoint_id or self.active_endpoint_id
        if selected_endpoint_id == "backup":
            return {"available": True, "endpoint_id": "backup", "current": "high",
                    "choices": [{"id": x, "label": x} for x in ("off", "low", "high")]}
        current = (
            self.settings_repository.get_think_level(selected_endpoint_id)
            if selected_endpoint_id is not None
            else None
        ) or "balanced"
        return {
            "available": True,
            "endpoint_id": selected_endpoint_id,
            "model_id": "stub-model",
            "current": current,
            "choices": [
                {"id": "off", "label": "off"},
                {"id": "low", "label": "low"},
                {"id": "deep", "label": "deep"},
            ],
        }

    def model_switch_advice(self, endpoint_id, request):
        from pal.llm.runtime import ModelSwitchAdvice
        return ModelSwitchAdvice(False)

    def apply_model_selection(self, endpoint_id, think_level):
        self.set_active_endpoint(endpoint_id)
        self.settings_repository.set_think_level(endpoint_id, think_level)

    def thinking_levels_snapshot(self) -> dict[str, str]:
        return dict(self.settings_repository.think_levels)

    def snapshot_turn_settings(self):
        from pal.llm.contracts import LLMTurnSettings
        self.refresh_runtime_settings()
        return LLMTurnSettings(thinking_levels=self.thinking_levels_snapshot())

    def set_think_level(self, think_level: str) -> str:
        if think_level not in {"off", "low", "deep"}:
            raise ValueError("invalid think level for stub; available: off, low, deep")
        assert self.active_endpoint_id is not None
        self.settings_repository.set_think_level(self.active_endpoint_id, think_level)
        self.think_level = think_level
        return think_level

    def set_active_endpoint(self, endpoint_id: str) -> str:
        normalized = str(endpoint_id).strip()
        self.settings_repository.set_active_llm_endpoint_id(normalized)
        self.active_endpoint_id = normalized or None
        return normalized

    def refresh_llm_endpoints(self) -> dict[str, object]:
        self.refresh_calls += 1
        return self.refresh_payload or {
            "enabled_count": 1,
            "configured_active_endpoint_id": "stub",
            "active_endpoint_id": "stub",
            "primary_endpoint_id": "stub",
            "added_endpoint_ids": [],
            "removed_endpoint_ids": [],
        }


class _FakeCapabilityRuntime:
    def __init__(self, text: str) -> None:
        self.text = text
        self.calls = []

    async def execute_async(self, call):
        self.calls.append(call)
        return CapabilityResult(status=RuntimeStatus.OK, text=self.text, llm_text=self.text)


class _BlockingInterruptHandle:
    def __init__(self) -> None:
        self.calls = 0
        self.started = asyncio.Event()
        self.release = asyncio.Event()

    async def cancel(self) -> None:
        self.calls += 1
        self.started.set()
        await self.release.wait()


class ControlPlaneTests(unittest.TestCase):
    def test_channel_ingress_promotes_slash_text_to_slash_command(self) -> None:
        endpoint = _StubEndpoint(
            endpoint=EndpointConfig(endpoint_id="socket_main", channel_kind="socket", binding_key="runtime.sock")
        )

        envelope = endpoint.accept_raw(
            {"text": "/think", "session_id": "sess-1", "request_id": "req-1"},
            event_kind=EventKind.USER_MESSAGE,
            correlation_id="req-1",
            reply_target={"session_id": "sess-1", "request_id": "req-1"},
        )

        self.assertIsNotNone(envelope)
        assert envelope is not None
        self.assertEqual(envelope.event.event_kind, EventKind.SLASH_COMMAND)

    def test_dynamic_command_registration_and_panel_rendering(self) -> None:
        plane = build_control_plane()
        plane.install_commands("test", (
            ControlCommandSpec(
                name="ping",
                handler=lambda invocation: ControlAction(
                    action_kind="invoke_capability",
                    target_scope="execution",
                    target_id="op_demo_ping",
                    args={"value": "pong"},
                    route=invocation.route,
                ),
                description="Ping a capability.",
                usage="/ping",
                show_in_panel=True,
                panel_button=True,
            ),
        ))

        from telegramify_markdown import convert
        rendered, _ = convert(plane.render_panel_text())

        self.assertIn("/control", rendered)
        self.assertIn("/think [level]", rendered)
        self.assertIn("/model [endpoint_id]", rendered)
        self.assertIn("/log [start|end]", rendered)
        self.assertIn("/ping", rendered)

    def test_think_without_argument_shows_current_level(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/think"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "show_think")

    def test_think_level_is_forwarded_for_provider_validation(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/think high"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "set_think")
        self.assertEqual(action.args["think_level"], "high")

    def test_think_max_is_a_distinct_canonical_level(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/think max"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "set_think")
        self.assertEqual(action.args["think_level"], "max")

    def test_model_without_argument_shows_current_model(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/model"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "show_model")
        self.assertEqual(action.target_scope, "runtime")

    def test_model_argument_sets_endpoint_id(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/model glm-5.2"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "set_model")
        self.assertEqual(action.target_scope, "runtime")
        self.assertEqual(action.args["endpoint_id"], "glm-5.2")

    def test_log_without_argument_shows_current_status(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/log"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "show_log")

    def test_log_start_and_end_parse_to_set_log(self) -> None:
        plane = build_control_plane()
        start = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/log start"},
            )
        )
        end = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/log end"},
            )
        )

        self.assertIsNotNone(start)
        self.assertIsNotNone(end)
        assert start is not None and end is not None
        self.assertEqual(start.action_kind, "set_log")
        self.assertTrue(start.args["prompt_log_enabled"])
        self.assertEqual(end.action_kind, "set_log")
        self.assertFalse(end.args["prompt_log_enabled"])

    def test_refresh_llm_endpoint_slash_command_bypasses_llm(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/refresh_llm_endpoint"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "refresh_llm_endpoint")
        self.assertEqual(action.target_scope, "runtime")
        from telegramify_markdown import convert
        self.assertIn("/refresh_llm_endpoint", convert(plane.render_panel_text())[0])

    def test_telegram_bot_mention_suffix_is_ignored_for_slash_commands(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/refresh_llm_endpoint@PalDevBot"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "refresh_llm_endpoint")

    def test_invalid_log_subcommand_is_invalid_command(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/log maybe"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "invalid_command")
        self.assertEqual(action.notes, "Use /log start or /log end.")

    def test_unknown_slash_command_parses_to_regular_message_fallback(self) -> None:
        plane = build_control_plane()
        action = plane.parse_event(
            ControlEvent(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/not_a_command should reach the model"},
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "fallback_user_message")
        self.assertEqual(action.args["command_name"], "not_a_command")
        self.assertEqual(action.args["raw_text"], "/not_a_command should reach the model")

    def test_control_handler_reemits_unknown_slash_command_as_user_message(self) -> None:
        plane = build_control_plane()
        handler = ControlEventHandler(control_plane=plane)
        route = ResponseHandle(
            endpoint_id="socket_main",
            reply_target={"session_id": "sess-1", "request_id": "req-1"},
        )
        channel_envelope = ChannelIngressCompiler().compile(ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={
                    "text": "/not_a_command should reach the model",
                    "command_name": "not_a_command",
                    "argv": ["should", "reach", "the", "model"],
                },
                correlation_id="req-1",
                event_id="turn-1",
            ),
            endpoint=EndpointConfig(endpoint_id="socket_main", channel_kind="socket", binding_key="runtime.sock"),
            response_handle=route,
        ))

        derived = handler.handle(
            EventEnvelope(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload=channel_envelope,
                correlation_id="req-1",
                event_id="outer-1",
            ),
            context=None,
        )

        self.assertIsNotNone(derived)
        assert derived is not None
        self.assertEqual(len(derived), 1)
        fallback = derived[0]
        self.assertEqual(fallback.event_kind, EventKind.USER_MESSAGE)
        self.assertIsInstance(fallback.payload, ChannelEnvelope)
        fallback_channel = fallback.payload
        assert isinstance(fallback_channel, ChannelEnvelope)
        self.assertEqual(fallback_channel.event.event_kind, EventKind.USER_MESSAGE)
        self.assertIsInstance(fallback_channel.event.payload, LLMMessageIR)
        self.assertEqual(fallback_channel.event.payload.text, "/not_a_command should reach the model")
        self.assertEqual(channel_envelope.slash_input.argv, ("should", "reach", "the", "model"))
        self.assertEqual(dict(fallback_channel.event.payload.metadata), {})
        self.assertIsNone(fallback_channel.slash_input)
        self.assertEqual(fallback_channel.event.event_id, "turn-1")
        self.assertEqual(fallback_channel.response_handle.reply_target["request_id"], "req-1")

    def test_registered_slash_command_handler_none_does_not_fallback_to_user_message(self) -> None:
        plane = build_control_plane()
        plane.install_commands("test", (
            ControlCommandSpec(
                name="noop",
                handler=lambda invocation: None,
                description="Swallow command.",
                usage="/noop",
            ),
        ))
        handler = ControlEventHandler(control_plane=plane)
        channel_envelope = ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "/noop should not reach the model"},
                correlation_id="req-1",
                event_id="turn-1",
            ),
            endpoint=EndpointConfig(endpoint_id="socket_main", channel_kind="socket", binding_key="runtime.sock"),
            response_handle=ResponseHandle(endpoint_id="socket_main", reply_target={"request_id": "req-1"}),
        )

        derived = handler.handle(
            EventEnvelope(
                event_kind=EventKind.SLASH_COMMAND,
                source_kind=SourceKind.CHANNEL,
                payload=channel_envelope,
            ),
            context=None,
        )

        self.assertEqual(derived, [])

    def test_log_interactions_generate_typed_actions(self) -> None:
        plane = build_control_plane()
        route = ControlRoute(
            endpoint_id="telegram_main",
            channel_kind="telegram",
            reply_target={"chat_id": "42"},
            control_scope_key="telegram:telegram_main:42:root",
        )

        open_action = plane.handle_interaction(
            InteractionResult(
                interaction_id="ctl_panel_1",
                interaction_kind="control_panel",
                action_key="control.log.open",
                route=route,
            )
        )
        start_action = plane.handle_interaction(
            InteractionResult(
                interaction_id="ctl_panel_1",
                interaction_kind="control_panel",
                action_key="control.log.start",
                route=route,
            )
        )
        end_action = plane.handle_interaction(
            InteractionResult(
                interaction_id="ctl_panel_1",
                interaction_kind="control_panel",
                action_key="control.log.end",
                route=route,
            )
        )

        self.assertIsNotNone(open_action)
        self.assertIsNotNone(start_action)
        self.assertIsNotNone(end_action)
        assert open_action is not None and start_action is not None and end_action is not None
        self.assertEqual(open_action.action_kind, "show_log")
        self.assertEqual(start_action.action_kind, "set_log")
        self.assertTrue(start_action.args["prompt_log_enabled"])
        self.assertEqual(start_action.args["interaction_origin"], "button")
        self.assertEqual(end_action.action_kind, "set_log")
        self.assertFalse(end_action.args["prompt_log_enabled"])

    def test_model_interactions_generate_typed_actions(self) -> None:
        plane = build_control_plane()
        route = ControlRoute(
            endpoint_id="telegram_main",
            channel_kind="telegram",
            reply_target={"chat_id": "42"},
            control_scope_key="telegram:telegram_main:42:root",
        )

        open_action = plane.handle_interaction(
            InteractionResult(
                interaction_id="ctl_panel_1",
                interaction_kind="control_panel",
                action_key="control.model.open",
                route=route,
            )
        )
        set_action = plane.handle_interaction(
            InteractionResult(
                interaction_id="ctl_panel_1",
                interaction_kind="control_panel",
                action_key="control.model.set",
                action_args={"endpoint_id": "glm-5.2"},
                route=route,
            )
        )

        self.assertIsNotNone(open_action)
        self.assertIsNotNone(set_action)
        assert open_action is not None and set_action is not None
        self.assertEqual(open_action.action_kind, "show_model")
        self.assertEqual(open_action.args["interaction_origin"], "button")
        self.assertEqual(set_action.action_kind, "set_model")
        self.assertEqual(set_action.args["endpoint_id"], "glm-5.2")
        self.assertEqual(set_action.args["interaction_origin"], "button")

    def test_unknown_interaction_action_normalizes_to_invalid_command(self) -> None:
        plane = build_control_plane()
        route = ControlRoute(
            endpoint_id="telegram_main",
            channel_kind="telegram",
            reply_target={"chat_id": "42"},
            control_scope_key="telegram:telegram_main:42:root",
        )

        action = plane.handle_interaction(
            InteractionResult(
                interaction_id="ix-1",
                interaction_kind="control_panel",
                action_key="control.unknown.action",
                route=route,
            )
        )

        self.assertIsNotNone(action)
        assert action is not None
        self.assertEqual(action.action_kind, "invalid_command")
        self.assertEqual(action.args["interaction_origin"], "button")

    def test_route_prefers_provider_supplied_control_scope_key(self) -> None:
        envelope = ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.USER_MESSAGE,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "hello", "chat_id": "42"},
                correlation_id="msg-1",
                event_id="turn-1",
            ),
            endpoint=EndpointConfig(endpoint_id="telegram_main", channel_kind="telegram", binding_key=""),
            response_handle=ResponseHandle(
                endpoint_id="telegram_main",
                reply_target={
                    "chat_id": "42",
                    "message_id": "99",
                    "control_scope_key": "telegram:telegram_main:42:root",
                },
            ),
        )

        route = route_from_channel_envelope(envelope)

        self.assertEqual(route.control_scope_key, "telegram:telegram_main:42:root")

    def test_control_scope_fallback_is_channel_neutral(self) -> None:
        scope = derive_control_scope_key(
            endpoint_id="demo_main",
            channel_kind="demo_chat",
            reply_target={"conversation_id": "conv-42", "message_id": "99"},
            payload={"text": "hello"},
        )

        self.assertEqual(scope, "channel:demo_main:conversation_id=conv-42")


class PalControlFlowTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self) -> None:
        self.core = build_core()
        register_core_with_core(self.core)

        self.channel_runtime = ChannelRuntime()
        self.endpoint = _StubEndpoint(
            endpoint=EndpointConfig(endpoint_id="socket_main", channel_kind="socket", binding_key="runtime.sock")
        )
        self.endpoint.sent_statuses = []
        self.channel_runtime.register_endpoint(self.endpoint)
        register_channel_with_core(self.core.context, self.channel_runtime)

        self.settings_repository = _FakeSettingsRepository()
        self.llm_runtime = _FakeLLMRuntime(settings_repository=self.settings_repository)
        replace_llm(self.core, self.llm_runtime)

        self.memory_service = MemoryService()
        register_memory_with_core(self.core.context, self.memory_service)

        self.control_plane = ControlPlane()
        register_control_with_core(self.core.context, self.control_plane)

        self.route = ControlRoute(
            endpoint_id="socket_main",
            channel_kind="socket",
            reply_target={"session_id": "sess-1", "request_id": "req-1"},
            control_scope_key="socket:socket_main:sess-1",
            correlation_id="req-1",
        )

    def _make_channel_envelope(
        self,
        *,
        turn_id: str,
        request_id: str,
        session_id: str = "sess-1",
        text: str = "hello",
    ) -> ChannelEnvelope:
        return ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.USER_MESSAGE,
                source_kind=SourceKind.CHANNEL,
                payload={"text": text, "session_id": session_id, "request_id": request_id},
                correlation_id=request_id,
                event_id=turn_id,
            ),
            endpoint=self.endpoint.endpoint,
            response_handle=ResponseHandle(
                endpoint_id="socket_main",
                reply_target={
                    "session_id": session_id,
                    "request_id": request_id,
                    "control_scope_key": f"socket:socket_main:{session_id}",
                },
            ),
        )

    def _seed_l1_tool_protocol(self) -> None:
        self.memory_service.begin_l1_turn("turn-tool-memory", user_text="hello")
        self.memory_service.upsert_l1_assistant(
            "turn-tool-memory",
            LLMMessageIR(
                role=MessageRole.ASSISTANT,
                parts=(
                    TextPartIR("checking runtime state"),
                    new_tool_call(call_id="call_1", name="shell", args={"cmd": "date"}),
                ),
                semantic_kind=L1MessageKind.ASSISTANT_TOOL_CALL,
            ),
        )
        self.memory_service.append_l1_tool_result(
            "turn-tool-memory",
            ToolResultIR(
                call_id="call_1",
                name="shell",
                content="large tool result that remains durable",
            ),
        )
        self.memory_service.upsert_l1_assistant(
            "turn-tool-memory",
            LLMMessageIR(
                role=MessageRole.ASSISTANT,
                parts=(TextPartIR("final answer"),),
                semantic_kind=L1MessageKind.ASSISTANT_REPLY,
            ),
        )
        self.memory_service.settle_l1_turn("turn-tool-memory")

    async def test_l1_commit_persists_full_tool_protocol_by_default(self) -> None:
        self._seed_l1_tool_protocol()
        transcript = self.memory_service.l1_store.items[-1]
        self.assertEqual([message.role for message in transcript], ["user", "assistant", "tool", "assistant"])
        self.assertEqual(transcript[1].tool_calls[0]["id"], "call_1")
        self.assertEqual(transcript[2].tool_call_id, "call_1")
        self.assertEqual(transcript[2].content, "large tool result that remains durable")
        self.assertFalse(any(hasattr(message, "tool_trace") for message in transcript))

    async def test_l1_commit_persists_full_tool_protocol_when_prompt_log_enabled(self) -> None:
        self._seed_l1_tool_protocol()
        transcript = self.memory_service.l1_store.items[-1]
        self.assertEqual([message.role for message in transcript], ["user", "assistant", "tool", "assistant"])
        self.assertEqual(transcript[1].tool_calls[0]["id"], "call_1")
        self.assertEqual(transcript[2].tool_call_id, "call_1")
        self.assertEqual(transcript[2].content, "large tool result that remains durable")

    async def test_set_think_updates_future_turn_snapshot_only(self) -> None:
        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="set_think",
                target_scope="runtime",
                args={"think_level": "deep"},
                route=self.route,
            )
        )
        envelope = ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.USER_MESSAGE,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "hello", "session_id": "sess-1", "request_id": "req-1"},
            ),
            endpoint=self.endpoint.endpoint,
            response_handle=ResponseHandle(endpoint_id="socket_main", reply_target={"session_id": "sess-1", "request_id": "req-1"}),
        )
        continuation = self.core.turn_manager.start(envelope)

        self.settings_repository.set_think_level("stub", "low")
        self.llm_runtime.refresh_runtime_settings()
        prompt = self.core.turn_executor.build_turn_prompt(
            continuation,
            PromptAssemblyContext(event=envelope.event, core_mode="default"),
            max_output_tokens=64,
        )

        self.assertEqual(continuation.turn_settings_snapshot["think_levels"], {"stub": "deep"})
        self.assertEqual(prompt.metadata["think_levels"], {"stub": "deep"})

    async def test_turn_prompt_carries_complete_tool_schema_for_llm_preflight(self) -> None:
        envelope = self._make_channel_envelope(turn_id="turn-budget-tools", request_id="req-budget-tools", text="hello")
        continuation = self.core.turn_manager.start(envelope)
        tools = [
            {
                "type": "function",
                "function": {
                    "name": "op_test_tool",
                    "description": "tool schema budget",
                    "parameters": {
                        "type": "object",
                        "properties": {"payload": {"type": "string", "description": "x" * 120}},
                    },
                },
            }
        ]

        prompt = self.core.turn_executor.build_turn_prompt(
            continuation,
            PromptAssemblyContext(event=envelope.event, core_mode="default"),
            max_output_tokens=64,
            tools=tools,
        )

        tool, = prompt.tools
        self.assertEqual(tool.name, "op_test_tool")
        self.assertEqual(tool.description, "tool schema budget")
        self.assertEqual(tool.input_schema, tools[0]["function"]["parameters"])

    async def test_typed_ingress_keeps_precompiled_control_scope_binding(self) -> None:
        envelope = ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.USER_MESSAGE,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "hello", "session_id": "payload-session"},
                event_id="turn-scope-capture",
            ),
            endpoint=EndpointConfig("custom", "custom", "custom"),
            response_handle=ResponseHandle("custom", {}),
        )

        prepared = await self.core._prepare_channel_turn_async(envelope)
        continuation = self.core.turn_manager.start(
            prepared,
            delivery_binding=prepared.opening_delivery_binding,
        )

        self.assertEqual(
            continuation.control_scope_key,
            "channel:custom:session_id=payload-session",
        )
        self.assertIsInstance(continuation.opening_event.payload, LLMMessageIR)
        self.assertEqual(
            route_from_channel_envelope(prepared).control_scope_key,
            "channel:custom:session_id=payload-session",
        )

    async def test_set_log_updates_future_turn_snapshot_only(self) -> None:
        class DebugAwarePort:
            def __init__(inner_self) -> None:
                inner_self.values: list[bool] = []

            async def set_prompt_log_enabled(inner_self, enabled: bool) -> None:
                inner_self.values.append(enabled)

        dependent = DebugAwarePort()
        from pal.core.module_registry import ModuleHandle, MODULE_TIER_DETACHABLE
        async def update_logging(payload):
            await dependent.set_prompt_log_enabled(payload["enabled"])
        self.core.context.register_module(ModuleHandle(
            module_id="debug_aware", tier=MODULE_TIER_DETACHABLE,
            control_observers={"core.prompt_log.changed": update_logging}))
        first = self._make_channel_envelope(turn_id="turn-log-1", request_id="req-log-1")
        continuation = self.core.turn_manager.start(first)
        self.assertFalse(continuation.turn_settings_snapshot["prompt_log_enabled"])

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="set_log",
                target_scope="runtime",
                args={"prompt_log_enabled": True},
                route=self.route,
            )
        )

        self.assertFalse(continuation.turn_settings_snapshot["prompt_log_enabled"])
        second = self._make_channel_envelope(turn_id="turn-log-2", request_id="req-log-2")
        second_continuation = self.core.turn_manager.start(second)
        self.assertTrue(second_continuation.turn_settings_snapshot["prompt_log_enabled"])
        self.assertEqual(dependent.values, [True])

    async def test_refresh_llm_endpoint_control_action_updates_runtime_directly(self) -> None:
        self.llm_runtime.refresh_payload = {
            "enabled_count": 2,
            "configured_active_endpoint_id": "old",
            "active_endpoint_id": None,
            "primary_endpoint_id": "new",
            "added_endpoint_ids": ["new"],
            "removed_endpoint_ids": ["old"],
        }

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="refresh_llm_endpoint",
                target_scope="runtime",
                route=self.route,
            )
        )

        self.assertEqual(self.llm_runtime.refresh_calls, 1)
        self.assertIn("LLM endpoints refreshed.", self.endpoint.outbox[-1].text)
        self.assertIn("Primary endpoint for future turns: new", self.endpoint.outbox[-1].text)
        self.assertIn("Removed/disabled: old", self.endpoint.outbox[-1].text)

    async def test_refresh_llm_endpoint_also_refreshes_loaded_bunshin_runtime(self) -> None:
        class BunshinPort:
            calls = 0

            async def refresh_llm_endpoints(inner_self):
                inner_self.calls += 1
                return {"ok": True, "runtime_loaded": True, "refreshed": True}

        bunshin = BunshinPort()
        from pal.core.module_registry import ModuleHandle, MODULE_TIER_DETACHABLE
        async def refresh_endpoints(payload):
            await bunshin.refresh_llm_endpoints()
        self.core.context.register_module(ModuleHandle(
            module_id="dependent_llm", tier=MODULE_TIER_DETACHABLE,
            control_observers={"llm.endpoints.changed": refresh_endpoints}))

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="refresh_llm_endpoint",
                target_scope="runtime",
                route=self.route,
            )
        )

        self.assertEqual(bunshin.calls, 1)
        self.assertIn(
            "LLM endpoints refreshed.",
            self.endpoint.outbox[-1].text,
        )

    async def test_show_model_lists_enabled_endpoints_and_marks_current(self) -> None:
        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="show_model",
                target_scope="runtime",
                route=self.route,
            )
        )

        statuses = list(self.endpoint.status_outbox)
        self.assertGreaterEqual(len(statuses), 2)
        self.assertEqual(statuses[-2].kind, "interactive_update")
        spec = statuses[-2].payload["spec"]
        self.assertIn("Active: **stub**", spec.text)
        self.assertIn("**test**", spec.text)
        self.assertIn("**Stub LLM (stub) (active)**", spec.text)
        self.assertIn("• Backup LLM (backup)", spec.text)
        flattened = [button for row in spec.buttons for button in row]
        self.assertTrue(
            any(
                button.label == "> Stub LLM (stub)"
                and button.action_key == "control.model.set"
                and button.action_args == {"endpoint_id": "stub"}
                for button in flattened
            )
        )
        self.assertTrue(
            any(
                button.label == "Backup LLM (backup)"
                and button.action_key == "control.model.set"
                and button.action_args == {"endpoint_id": "backup"}
                for button in flattened
            )
        )

    async def test_set_model_updates_active_endpoint_for_future_turns(self) -> None:
        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="set_model",
                target_scope="runtime",
                args={"endpoint_id": "backup"},
                route=self.route,
            )
        )

        self.assertEqual(self.settings_repository.get_active_llm_endpoint_id(), "stub")
        request = self.core.state.control_scopes[self.route.control_scope_key].pending_requests["model_switch"]
        await self.core.handle_control_action_async(ControlAction(
            action_kind="model_switch_step", target_scope="runtime", route=self.route,
            args={"request_id": request.request_id, "operation": "think", "think_level": "high"},
        ))
        self.assertEqual(self.settings_repository.get_active_llm_endpoint_id(), "backup")
        self.assertEqual(self.llm_runtime.active_endpoint_id, "backup")
        self.assertIn("Model updated to backup.", self.endpoint.outbox[-1].text)

    async def test_button_model_selection_opens_endpoint_think_level_submenu(self) -> None:
        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="set_model",
                target_scope="runtime",
                args={
                    "endpoint_id": "backup",
                    "interaction_origin": "button",
                    "interaction_id": "ctl_panel_1",
                    "interaction_kind": "control_panel",
                },
                route=self.route,
            )
        )

        statuses = list(self.endpoint.status_outbox)
        self.assertGreaterEqual(len(statuses), 2)
        self.assertEqual(statuses[-2].kind, "interactive_update")
        spec = statuses[-2].payload["spec"]
        self.assertEqual(self.llm_runtime.active_endpoint_id, "stub")
        self.assertIn("Select thinking level for backup", spec.text)
        flattened = [button for row in spec.buttons for button in row]
        self.assertEqual(
            [button.action_args.get("think_level") for button in flattened[:-1]],
            ["off", "low", "high"],
        )
        self.assertEqual(flattened[-1].label, "Back to models")
        self.assertEqual(flattened[-1].action_key, "control.model.cancel")

    async def test_set_model_rejects_unknown_endpoint(self) -> None:
        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="set_model",
                target_scope="runtime",
                args={"endpoint_id": "missing"},
                route=self.route,
            )
        )

        self.assertEqual(self.settings_repository.get_active_llm_endpoint_id(), "stub")
        self.assertIn("Unknown enabled model endpoint: missing.", self.endpoint.outbox[-1].text)
        self.assertIn("Available endpoints: stub, backup", self.endpoint.outbox[-1].text)

    async def test_slash_command_with_telegram_bot_suffix_runs_end_to_end(self) -> None:
        self.core.bind_async_wakeup_sources()
        self.endpoint.accept_raw(
            {"text": "/control@PalDevBot", "session_id": "sess-1", "request_id": "req-mention"},
            event_kind=EventKind.USER_MESSAGE,
            correlation_id="req-mention",
            reply_target={"session_id": "sess-1", "request_id": "req-mention"},
        )

        processed = await self.core.run_until_idle_async(max_iterations=16)

        self.assertIn(EventKind.SLASH_COMMAND, [item.event_kind for item in processed])
        self.assertTrue(hasattr(self.endpoint, "sent_replies"))
        self.assertIn("Pal Control Panel", self.endpoint.sent_replies[-1][0])

    async def test_show_log_reports_current_status(self) -> None:
        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="show_log",
                target_scope="runtime",
                route=self.route,
            )
        )

        statuses = list(self.endpoint.status_outbox)
        self.assertGreaterEqual(len(statuses), 2)
        self.assertEqual(statuses[-2].kind, "interactive_update")
        self.assertEqual(statuses[-2].payload["spec"].text, "**Debug log:** **off**\n\nUse /log start or /log end. Changes apply to new turns and Bunshin role runs only.")

    async def test_base_channel_falls_back_to_interaction_text(self) -> None:
        delivery = ControlDelivery(
            delivery_kind="interactive_open",
            route=self.route,
            interaction=control_interactions.build_terminal_interaction(
                interaction_id="ix-fallback",
                interaction_kind="control_panel",
                route=self.route,
                text="Fallback text.",
            ),
        )

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="interactive_open",
                target_scope="interaction",
                route=self.route,
                delivery=delivery,
            )
        )
        self.endpoint.flush_status_outbox()

        self.assertEqual(self.endpoint.sent_replies[-1][0], "Fallback text.")

    async def test_button_backed_set_log_resolves_interaction(self) -> None:
        route = ControlRoute(
            endpoint_id="socket_main",
            channel_kind="telegram",
            reply_target={"chat_id": "42", "message_id": "12"},
            control_scope_key="telegram:telegram_main:42:root",
            correlation_id="tg-1",
        )

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="set_log",
                target_scope="runtime",
                args={
                    "prompt_log_enabled": True,
                    "interaction_origin": "button",
                    "interaction_id": "ctl_panel_1",
                    "interaction_kind": "control_panel",
                },
                route=route,
            )
        )

        statuses = list(self.endpoint.status_outbox)
        self.assertGreaterEqual(len(statuses), 2)
        self.assertTrue(self.core.state.prompt_log_enabled)
        self.assertEqual(statuses[-2].kind, "interactive_resolve")
        self.assertEqual(statuses[-2].payload["spec"].text, "Debug logging enabled for new turns and Bunshin role runs.")
        self.assertEqual(statuses[-1].kind, "working_stop")

    async def test_log_panel_marks_current_status(self) -> None:
        route = ControlRoute(
            endpoint_id="socket_main",
            channel_kind="telegram",
            reply_target={"chat_id": "42", "message_id": "12"},
            control_scope_key="telegram:telegram_main:42:root",
            correlation_id="tg-1",
        )
        self.core.state.prompt_log_enabled = True

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="show_log",
                target_scope="runtime",
                route=route,
            )
        )

        statuses = list(self.endpoint.status_outbox)
        self.assertGreaterEqual(len(statuses), 2)
        self.assertEqual(statuses[-2].kind, "interactive_update")
        spec = statuses[-2].payload["spec"]
        flattened = [button for row in spec.buttons for button in row]
        self.assertEqual(spec.text, "**Debug log:** **on**\n\nUse /log start or /log end. Changes apply to new turns and Bunshin role runs only.")
        self.assertTrue(any(button.label == "> Start logging" and button.action_key == "control.log.start" for button in flattened))
        self.assertTrue(any(button.label == "Stop logging" and button.action_key == "control.log.end" for button in flattened))

    async def test_prompt_log_writes_when_turn_snapshot_enabled(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            self.core.config = RuntimeConfig(runtime_root=Path(tmp))
            envelope = self._make_channel_envelope(turn_id="turn-log-file", request_id="req-log-file")
            binding = TurnDeliveryBinding.from_envelope(envelope, control_scope_key="socket:socket_main:sess-1")
            continuation = TurnContinuation(
                turn_id="turn-log-file",
                opening_event=envelope.event,
                delivery_binding=binding,
                program=channel_turn_program(envelope.event),
                correlation_id="req-log-file",
                control_scope_key="socket:socket_main:sess-1",
                turn_settings_snapshot={"think_level": "balanced", "prompt_log_enabled": True},
            )
            request = request_ir_from_prompt(
                messages=[
                    {"role": "user", "content": "hello"},
                    {
                        "role": "assistant",
                        "content": "",
                        "tool_calls": [
                            {
                                "id": "call_debug_1",
                                "type": "function",
                                "function": {"name": "demo", "arguments": "{}"},
                            }
                        ],
                    },
                    {"role": "tool", "tool_call_id": "call_debug_1", "content": "debug tool result"},
                ],
                max_output_tokens=64,
                tools=[{"type": "function", "function": {"name": "demo", "parameters": {}}}],
            )

            with patch.dict(os.environ, {"PAL_LOG_ROOT": tmp}):
                self.core._debug_log_prompt(continuation, request)
                self.core._debug_log_outcome(continuation, generation_result_from_values(text="world"))
                self.core._debug_log_reply(continuation, "final")

            content = (Path(tmp) / "pal.log").read_text(encoding="utf-8")
            self.assertIn("=== PAL PROMPT DEBUG ===", content)
            self.assertIn('"role": "assistant"', content)
            self.assertIn('"kind": "tool_call"', content)
            self.assertIn('"call_id": "call_debug_1"', content)
            self.assertIn('"role": "tool"', content)
            self.assertIn('"kind": "tool_result"', content)
            self.assertIn("debug tool result", content)
            self.assertIn("=== PAL LLM OUTCOME ===", content)
            self.assertIn("=== PAL REPLY ===", content)

    async def test_prompt_log_skips_when_turn_snapshot_disabled(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            self.core.config = RuntimeConfig(runtime_root=Path(tmp))
            envelope = self._make_channel_envelope(turn_id="turn-log-file-off", request_id="req-log-file-off")
            binding = TurnDeliveryBinding.from_envelope(envelope, control_scope_key="socket:socket_main:sess-1")
            continuation = TurnContinuation(
                turn_id="turn-log-file-off",
                opening_event=envelope.event,
                delivery_binding=binding,
                program=channel_turn_program(envelope.event),
                correlation_id="req-log-file-off",
                control_scope_key="socket:socket_main:sess-1",
                turn_settings_snapshot={"think_level": "balanced", "prompt_log_enabled": False},
            )
            request = request_ir_from_prompt(messages=[{"role": "user", "content": "hello"}], max_output_tokens=64)

            with patch.dict(os.environ, {"PAL_LOG_ROOT": tmp}):
                self.core._debug_log_prompt(continuation, request)

            self.assertFalse((Path(tmp) / "pal.log").exists())

    async def test_core_publishes_control_catalog_to_channel_endpoint(self) -> None:
        await self.core.publish_control_catalog_async(endpoint_id="socket_main")

        self.assertTrue(self.endpoint.has_queued_status())
        queued = list(self.endpoint.status_outbox)
        self.assertEqual(len(queued), 1)
        self.assertEqual(queued[0].kind, "control_catalog")
        commands = list(queued[0].payload.get("commands") or [])
        self.assertTrue(any(item.get("command") == "control" for item in commands))
        self.assertTrue(any(item.get("command") == "model" for item in commands))
        self.assertTrue(any(item.get("command") == "refresh_llm_endpoint" for item in commands))

    async def test_generic_channel_endpoint_handles_interaction_buttons_without_telegram(self) -> None:
        spec = InteractionMessageSpec(
            interaction_id="generic_panel",
            interaction_kind="control_panel",
            route=self.route,
            text="Generic control panel",
            buttons=((InteractionButtonSpec(label="Think", action_key="control.think.open"),),),
        )
        self.endpoint.queue_status(
            "interactive_update",
            payload={"spec": spec},
            response_handle=self.endpoint.build_response_handle(reply_target=self.route.reply_target),
        )

        self.endpoint.flush_status_outbox()

        self.assertIn("generic_panel", self.endpoint._interactive_messages)
        self.assertEqual(self.endpoint.sent_replies[-1][0], "Generic control panel")
        result = self.endpoint.interaction_result_from_token("generic_panel", "b0")
        self.assertIsNotNone(result)
        assert result is not None
        self.assertEqual(result.action_key, "control.think.open")
        envelope = self.endpoint.emit_interaction_result(
            result,
            correlation_id="generic-callback",
            reply_target=self.route.reply_target,
        )

        self.assertIsNotNone(envelope)
        drained = self.endpoint.poll()
        self.assertEqual(drained[-1].event.event_kind, EventKind.INTERACTION_RESULT)
        self.assertIsInstance(drained[-1].event.payload, InteractionResult)

    async def test_generic_channel_endpoint_delivers_llm_waiting_status_as_transient_text(self) -> None:
        self.endpoint.queue_status(
            "llm_waiting",
            payload={"text": "LLM is still processing · 2m elapsed."},
            response_handle=self.endpoint.build_response_handle(
                reply_target=self.route.reply_target
            ),
        )

        self.endpoint.flush_status_outbox()

        self.assertEqual(
            self.endpoint.sent_replies[-1][0],
            "LLM is still processing · 2m elapsed.",
        )

    async def test_channel_attach_replays_cached_control_catalog(self) -> None:
        await self.core.publish_control_catalog_async(endpoint_id="socket_main")
        self.endpoint.flush_status_outbox()
        self.endpoint.sent_statuses.clear()

        self.channel_runtime.detach_endpoint("socket_main")
        self.channel_runtime.attach_endpoint("socket_main")
        self.endpoint.flush_status_outbox()

        catalog_statuses = [item for item in self.endpoint.sent_statuses if item[0] == "control_catalog"]
        self.assertTrue(catalog_statuses)
        commands = list(catalog_statuses[-1][1].get("commands") or [])
        self.assertTrue(any(item.get("command") == "model" for item in commands))
        self.assertTrue(any(item.get("command") == "refresh_llm_endpoint" for item in commands))

    async def test_channel_replace_replays_cached_control_catalog_when_started(self) -> None:
        await self.channel_runtime.start_async()
        await self.core.publish_control_catalog_async(endpoint_id="socket_main")
        replacement = _StubEndpoint(
            endpoint=EndpointConfig(endpoint_id="socket_main", channel_kind="socket", binding_key="runtime.sock")
        )
        replacement.sent_statuses = []

        await self.channel_runtime.replace_endpoint_async(replacement)
        replacement.flush_status_outbox()

        catalog_statuses = [item for item in replacement.sent_statuses if item[0] == "control_catalog"]
        self.assertTrue(catalog_statuses)
        commands = list(catalog_statuses[-1][1].get("commands") or [])
        self.assertTrue(any(item.get("command") == "model" for item in commands))
        self.assertTrue(any(item.get("command") == "refresh_llm_endpoint" for item in commands))

    async def test_channel_replace_transfers_pending_reply_ownership(self) -> None:
        handle = self.endpoint.build_response_handle(
            reply_target=self.route.reply_target
        )
        reply_id = self.endpoint.queue_reply(
            "queued before reload",
            response_handle=handle,
        )
        await self.channel_runtime.start_async()
        replacement = _StubEndpoint(
            endpoint=EndpointConfig(
                endpoint_id="socket_main",
                channel_kind="socket",
                binding_key="runtime.sock",
            )
        )

        await self.channel_runtime.replace_endpoint_async(replacement)

        self.assertFalse(self.endpoint.outbox)
        self.assertEqual(
            replacement.sent_replies,
            [("queued before reload", dict(self.route.reply_target))],
        )
        hub = self.channel_runtime.inspect_endpoint_hub("socket_main")
        self.assertEqual(hub["lifecycle_state"], "attached")
        self.assertEqual(hub["buffered_delivery_count"], 0)
        delivered = [
            event
            for event in self.channel_runtime.mailbox.items
            if event.event_kind == EventKind.REPLY_DELIVERED
            and event.payload.get("reply_id") == reply_id
        ]
        self.assertEqual(len(delivered), 1)

    async def test_endpoint_hub_buffers_delivery_until_transition_completes(self) -> None:
        await self.channel_runtime.start_async()
        self.channel_runtime.begin_provider_transition(
            ["socket_main"],
            provider_id="socket",
        )

        envelope = self._make_channel_envelope(
            turn_id="turn-reload-fence",
            request_id="req-1",
        )
        reply_id = self.channel_runtime.queue_reply(
            TurnDeliveryBinding.from_envelope(
                envelope,
                control_scope_key=self.route.control_scope_key,
            ),
            "queued inside reload fence",
        )

        self.assertFalse(getattr(self.endpoint, "sent_replies", []))
        self.assertEqual(
            self.channel_runtime.inspect_endpoint_hub("socket_main")[
                "buffered_delivery_count"
            ],
            1,
        )
        replacement = _StubEndpoint(
            endpoint=EndpointConfig(
                endpoint_id="socket_main",
                channel_kind="socket",
                binding_key="runtime.sock",
            )
        )
        await self.channel_runtime.replace_endpoint_async(
            replacement,
            manage_transition=False,
        )
        self.assertFalse(getattr(replacement, "sent_replies", []))

        self.channel_runtime.complete_provider_transition(["socket_main"])

        self.assertEqual(
            replacement.sent_replies,
            [
                (
                    "queued inside reload fence",
                    dict(envelope.response_handle.reply_target),
                )
            ],
        )
        self.assertEqual(
            self.channel_runtime.inspect_endpoint_hub("socket_main")[
                "lifecycle_state"
            ],
            "attached",
        )
        failures = [
            event
            for event in self.channel_runtime.mailbox.items
            if event.event_kind == EventKind.REPLY_FAILED
            and event.payload.get("reply_id") == reply_id
        ]
        self.assertFalse(failures)

    async def test_hub_transition_commit_from_worker_drains_on_owner_loop(self) -> None:
        owner_loop = asyncio.get_running_loop()

        class LoopCheckingEndpoint(_StubEndpoint):
            delivery_loop = None

            def send_reply(self, response_handle: ResponseHandle, text: str) -> None:
                self.delivery_loop = asyncio.get_running_loop()
                super().send_reply(response_handle, text)

        await self.channel_runtime.start_async()
        await asyncio.to_thread(
            self.channel_runtime.begin_provider_transition,
            ["socket_main"],
            provider_id="socket",
        )
        envelope = self._make_channel_envelope(
            turn_id="turn-worker-reload",
            request_id="req-worker-reload",
        )
        self.channel_runtime.queue_reply(
            TurnDeliveryBinding.from_envelope(
                envelope,
                control_scope_key=self.route.control_scope_key,
            ),
            "drain on channel owner",
        )
        replacement = LoopCheckingEndpoint(
            endpoint=EndpointConfig(
                endpoint_id="socket_main",
                channel_kind="socket",
                binding_key="runtime.sock",
            )
        )
        await self.channel_runtime.replace_endpoint_async(
            replacement,
            manage_transition=False,
        )

        await asyncio.to_thread(
            self.channel_runtime.complete_provider_transition,
            ["socket_main"],
        )

        self.assertIs(replacement.delivery_loop, owner_loop)
        self.assertEqual(replacement.sent_replies[0][0], "drain on channel owner")

    def test_hub_buffer_coalesces_ephemeral_updates_and_keeps_critical_overflow(self) -> None:
        envelope = self._make_channel_envelope(
            turn_id="turn-reload-buffer",
            request_id="req-buffer",
        )
        binding = TurnDeliveryBinding.from_envelope(
            envelope,
            control_scope_key=self.route.control_scope_key,
        )
        self.channel_runtime.begin_provider_transition(
            ["socket_main"],
            provider_id="socket",
        )

        self.channel_runtime.queue_stream_update(
            binding,
            ChannelStreamUpdate(kind="text_delta", text="hello "),
        )
        self.channel_runtime.queue_stream_update(
            binding,
            ChannelStreamUpdate(kind="text_delta", text="world"),
        )
        self.channel_runtime.queue_status(
            binding,
            "typing_start",
            payload={"phase": 1},
        )
        self.channel_runtime.queue_status(
            binding,
            "typing_start",
            payload={"phase": 2},
        )
        reply_id = self.channel_runtime.queue_reply(
            binding,
            "x" * (ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES + 1),
        )

        hub = self.channel_runtime.endpoint_hubs["socket_main"]
        self.assertEqual(len(hub.buffer), 3)
        self.assertEqual(hub.buffer[0].item.update.text, "hello world")
        self.assertEqual(hub.buffer[1].item.payload, {"phase": 2})
        self.assertEqual(hub.buffer[2].delivery_id, reply_id)
        self.assertTrue(hub.overflowed)

    def test_physical_hub_removal_reroutes_backlog_to_recovery_endpoint(self) -> None:
        recovery = _StubEndpoint(
            endpoint=EndpointConfig(
                endpoint_id="socket_recovery",
                channel_kind="socket",
                binding_key="recovery.sock",
            )
        )
        self.channel_runtime.register_endpoint(recovery)
        self.channel_runtime.set_recovery_endpoint("socket_recovery")
        self.channel_runtime.begin_endpoint_transition(
            "socket_main",
            provider_id="demo",
        )
        envelope = self._make_channel_envelope(
            turn_id="turn-provider-removed",
            request_id="req-provider-removed",
        )
        reply_id = self.channel_runtime.queue_reply(
            TurnDeliveryBinding.from_envelope(
                envelope,
                control_scope_key=self.route.control_scope_key,
            ),
            "survive physical removal",
        )
        self.channel_runtime.endpoint_registry.unregister("socket_main")
        origin_hub = self.channel_runtime.get_endpoint_hub("socket_main")
        origin_hub.transport_backlog.extend(
            (
                {
                    "type": "text_delta",
                    "request_id": "provider-request",
                    "text": "raw transport reply",
                    "_pal_delivery_id": "transport-1",
                },
                {
                    "type": "done",
                    "request_id": "provider-request",
                    "finish_reason": "stop",
                    "_pal_delivery_id": "transport-2",
                },
            )
        )

        removed = self.channel_runtime.remove_endpoint_hub("socket_main")

        self.assertTrue(removed)
        self.assertIsNone(self.channel_runtime.get_endpoint_hub("socket_main"))
        self.assertFalse(self.channel_runtime.get_endpoint_hub("socket_recovery").buffer)
        self.assertEqual(len(recovery.sent_replies), 1)
        self.assertIn("rerouted from removed channel", recovery.sent_replies[0][0])
        self.assertIn("survive physical removal", recovery.sent_replies[0][0])
        delivered_ids = {
            event.payload.get("reply_id")
            for event in self.channel_runtime.mailbox.items
            if event.event_kind == EventKind.REPLY_DELIVERED
        }
        self.assertIn(reply_id, delivered_ids)
        recovery_transport = list(
            self.channel_runtime.get_endpoint_hub("socket_recovery").transport_backlog
        )
        self.assertEqual([frame["_pal_delivery_id"] for frame in recovery_transport], [
            "transport-1",
            "transport-2",
        ])
        self.assertTrue(
            all(
                str(frame["request_id"]).startswith("task-notification:recovery:")
                for frame in recovery_transport
            )
        )
        self.assertEqual(
            {frame["request_id"] for frame in recovery_transport},
            {recovery_transport[0]["request_id"]},
        )
        self.assertIn("rerouted from removed channel", recovery_transport[0]["text"])

    async def test_channel_replace_from_running_channel_loop_requires_async_api(self) -> None:
        await self.channel_runtime.start_async()
        replacement = _StubEndpoint(
            endpoint=EndpointConfig(endpoint_id="socket_main", channel_kind="socket", binding_key="runtime.sock")
        )

        with self.assertRaisesRegex(RuntimeError, "use replace_endpoint_async"):
            self.channel_runtime.replace_endpoint(replacement)
        self.assertIs(self.channel_runtime.get_endpoint("socket_main"), self.endpoint)

        await self.channel_runtime.replace_endpoint_async(replacement)

        self.assertIs(self.channel_runtime.get_endpoint("socket_main"), replacement)

    async def test_channel_replace_start_failure_preserves_old_endpoint(self) -> None:
        class FailingStartEndpoint(_StubEndpoint):
            async def start_async(self) -> None:
                raise RuntimeError("start failed")

        await self.channel_runtime.start_async()
        replacement = FailingStartEndpoint(
            endpoint=EndpointConfig(endpoint_id="socket_main", channel_kind="socket", binding_key="runtime.sock")
        )

        with self.assertRaisesRegex(RuntimeError, "start failed"):
            await self.channel_runtime.replace_endpoint_async(replacement)

        self.assertIs(self.channel_runtime.get_endpoint("socket_main"), self.endpoint)

    async def test_channel_replace_start_failure_returns_transport_backlog_to_old_endpoint(self) -> None:
        class FailingStartEndpoint(_StubEndpoint):
            async def start_async(self) -> None:
                raise RuntimeError("start failed")

        self.endpoint._unacknowledged_frames = deque()
        hub = self.channel_runtime.get_endpoint_hub("socket_main")
        self.assertIsNotNone(hub)
        hub.transport_backlog.append({"type": "text_delta", "text": "preserve"})
        replacement = FailingStartEndpoint(
            endpoint=EndpointConfig(
                endpoint_id="socket_main",
                channel_kind="socket",
                binding_key="runtime.sock",
            )
        )
        replacement._unacknowledged_frames = deque()
        await self.channel_runtime.start_async()

        with self.assertRaisesRegex(RuntimeError, "start failed"):
            await self.channel_runtime.replace_endpoint_async(replacement)

        self.assertIs(self.channel_runtime.get_endpoint("socket_main"), self.endpoint)
        self.assertEqual(
            list(self.endpoint._unacknowledged_frames),
            [{"type": "text_delta", "text": "preserve"}],
        )
        self.assertFalse(hub.transport_backlog)

    async def test_channel_replace_rejects_soft_unhealthy_candidate(self) -> None:
        class SoftUnhealthyEndpoint(_StubEndpoint):
            def validate_replacement_startup(self) -> None:
                raise RuntimeError("candidate unhealthy")

        handle = self.endpoint.build_response_handle(reply_target=self.route.reply_target)
        reply_id = self.endpoint.queue_reply("preserve me", response_handle=handle)
        await self.channel_runtime.start_async()
        replacement = SoftUnhealthyEndpoint(
            endpoint=EndpointConfig(
                endpoint_id="socket_main",
                channel_kind="socket",
                binding_key="runtime.sock",
            )
        )

        with self.assertRaisesRegex(RuntimeError, "candidate unhealthy"):
            await self.channel_runtime.replace_endpoint_async(replacement)

        self.assertIs(self.channel_runtime.get_endpoint("socket_main"), self.endpoint)
        self.assertFalse(self.endpoint.outbox)
        self.assertEqual(
            self.endpoint.sent_replies,
            [("preserve me", dict(self.route.reply_target))],
        )
        hub = self.channel_runtime.inspect_endpoint_hub("socket_main")
        self.assertEqual(hub["lifecycle_state"], "attached")
        self.assertEqual(hub["buffered_delivery_count"], 0)

    async def test_channel_remove_stop_failure_preserves_endpoint(self) -> None:
        class FailingStopEndpoint(_StubEndpoint):
            async def stop_async(self) -> None:
                raise RuntimeError("stop failed")

        endpoint = FailingStopEndpoint(
            endpoint=EndpointConfig(endpoint_id="failing", channel_kind="socket", binding_key="runtime.sock")
        )
        self.channel_runtime.register_endpoint(endpoint)
        await self.channel_runtime.start_async()

        with self.assertRaisesRegex(RuntimeError, "stop failed"):
            await self.channel_runtime.remove_endpoint_async("failing")

        self.assertIs(self.channel_runtime.get_endpoint("failing"), endpoint)

    async def test_reset_request_is_deduplicated_and_expires(self) -> None:
        action = ControlAction(
            action_kind="open_reset_confirm",
            target_scope="memory",
            route=self.route,
        )

        await self.core.handle_control_action_async(action)
        scope_state = self.core.state.control_scopes[self.route.control_scope_key]
        first_request = scope_state.pending_requests["reset_confirm"]

        await self.core.handle_control_action_async(action)
        second_request = scope_state.pending_requests["reset_confirm"]

        self.assertEqual(first_request.request_id, second_request.request_id)

        second_request.expires_at = datetime(2000, 1, 1, tzinfo=timezone.utc)
        self.core.control_runtime.requests.put(second_request)
        await self.core.run_until_idle_async()
        self.assertNotIn("reset_confirm", scope_state.pending_requests)

    async def test_resident_quiesce_queues_new_turn_without_starting_it(self) -> None:
        self.core.state.resident_quiescing = True
        envelope = self._make_channel_envelope(turn_id="turn-quiescing", request_id="req-1")

        await self.core.schedule_channel_turn_async(envelope)

        self.assertNotIn(envelope.event.event_id, self.core.state.turn_tasks)
        self.assertEqual(len(self.core.state.pending_channel_turns), 1)
        self.assertFalse(self.endpoint.has_queued_replies())
        # Queuing must not emit working_stop: the queued envelope may later be
        # injected as an interjection without ever starting its own turn, so
        # stopping typing here would leave the chat silently idle while the
        # active turn is still running. working_stop is emitted only when the
        # turn actually ends.
        self.assertFalse(self.endpoint.has_queued_status())

    async def test_control_action_emits_typing_start_and_working_stop(self) -> None:
        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="show_think",
                target_scope="runtime",
                route=self.route,
            )
        )

        self.assertTrue(self.endpoint.has_queued_status())
        self.assertEqual(self.endpoint.status_outbox[0].kind, "typing_start")
        self.assertEqual(self.endpoint.status_outbox[-1].kind, "working_stop")

    async def test_non_interactive_capability_reply_preserves_full_text(self) -> None:
        text = "capability result " + ("x" * 320)
        runtime = _FakeCapabilityRuntime(text)
        self.core.context.execution_runtime = runtime

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="invoke_capability",
                target_scope="execution",
                target_id="op_demo_long",
                route=self.route,
            )
        )

        self.assertEqual(runtime.calls[0].name, "op_demo_long")
        self.assertTrue(self.endpoint.has_queued_replies())
        self.assertEqual(self.endpoint.outbox[-1].text, text)

    async def test_run_until_idle_flushes_working_stop_after_background_turn_completion(self) -> None:
        envelope = ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.USER_MESSAGE,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "hello", "session_id": "sess-1", "request_id": "req-1"},
            ),
            endpoint=self.endpoint.endpoint,
            response_handle=ResponseHandle(endpoint_id="socket_main", reply_target={"session_id": "sess-1", "request_id": "req-1"}),
        )

        async def _complete_turn(channel_envelope):
            _ = channel_envelope
            await asyncio.sleep(0)
            return None

        self.core.process_channel_turn_async = _complete_turn  # type: ignore[method-assign]

        await self.core.schedule_channel_turn_async(envelope)
        await self.core.run_until_idle_async(max_iterations=32)

        self.assertTrue(any(kind == "typing_start" for kind, _, _ in self.endpoint.sent_statuses))
        self.assertTrue(any(kind == "working_stop" for kind, _, _ in self.endpoint.sent_statuses))

    async def test_button_backed_set_think_resolves_interaction(self) -> None:
        route = ControlRoute(
            endpoint_id="telegram_main",
            channel_kind="telegram",
            reply_target={"chat_id": "42", "message_id": "12"},
            control_scope_key="telegram:telegram_main:42:root",
            correlation_id="tg-1",
        )

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="set_think",
                target_scope="runtime",
                args={
                    "think_level": "deep",
                    "interaction_origin": "button",
                    "interaction_id": "ctl_panel_1",
                    "interaction_kind": "control_panel",
                },
                route=route,
            )
        )

        statuses = list(self.channel_runtime.status_outbox)
        self.assertGreaterEqual(len(statuses), 2)
        self.assertEqual(statuses[-2].kind, "interactive_resolve")
        self.assertEqual(
            statuses[-2].payload["spec"].text,
            "Think level for stub updated to deep. This applies to new turns only.",
        )
        self.assertEqual(statuses[-1].kind, "working_stop")

    async def test_button_backed_interrupt_resolves_interaction(self) -> None:
        route = ControlRoute(
            endpoint_id="telegram_main",
            channel_kind="telegram",
            reply_target={"chat_id": "42", "message_id": "13"},
            control_scope_key="telegram:telegram_main:42:root",
            correlation_id="tg-2",
        )

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="interrupt_turn",
                target_scope="runtime",
                args={
                    "interaction_origin": "button",
                    "interaction_id": "ctl_panel_2",
                    "interaction_kind": "control_panel",
                },
                route=route,
            )
        )

        statuses = list(self.channel_runtime.status_outbox)
        self.assertGreaterEqual(len(statuses), 2)
        self.assertEqual(statuses[-2].kind, "interactive_resolve")
        self.assertEqual(statuses[-2].payload["spec"].text, "No active turn to interrupt.")
        self.assertEqual(statuses[-1].kind, "working_stop")

    async def test_control_panel_buttons_are_driven_by_command_specs(self) -> None:
        self.control_plane.install_commands("test", (
            ControlCommandSpec(
                name="ping",
                handler=lambda invocation: ControlAction(
                    action_kind="invoke_capability",
                    target_scope="execution",
                    target_id="op_demo_ping",
                    route=invocation.route,
                ),
                description="Ping a capability.",
                usage="/ping",
                show_in_panel=True,
                panel_button=True,
                panel_label="Ping Plugin",
            ),
        ))

        spec = control_interactions.build_control_panel_interaction(self.control_plane, self.route)
        flattened = [button for row in spec.buttons for button in row]

        self.assertTrue(any(button.label == "Think" and button.action_key == "control.think.open" for button in flattened))
        self.assertTrue(any(button.label == "Model" and button.action_key == "control.model.open" for button in flattened))
        self.assertTrue(any(button.label == "Log" and button.action_key == "control.log.open" for button in flattened))
        self.assertTrue(any(button.label == "Compact" and button.action_key == "control.compact.run" for button in flattened))
        self.assertTrue(any(button.label == "Interrupt" and button.action_key == "control.interrupt.run" for button in flattened))
        self.assertTrue(any(button.label == "Reset Memory" and button.action_key == "control.reset.open" for button in flattened))
        self.assertTrue(
            any(
                button.label == "Refresh LLM"
                and button.action_key == "control.command.run"
                and button.action_args == {"command_name": "refresh_llm_endpoint"}
                for button in flattened
            )
        )
        self.assertTrue(
            any(
                button.label == "Ping Plugin"
                and button.action_key == "control.command.run"
                and button.action_args == {"command_name": "ping"}
                for button in flattened
            )
        )

    async def test_interrupt_by_scope_marks_turn_and_aborts_stream(self) -> None:
        response_handle = ResponseHandle(
            endpoint_id="socket_main",
            reply_target={"session_id": "sess-1", "request_id": "req-1"},
        )
        envelope = ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.USER_MESSAGE,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "hello", "session_id": "sess-1", "request_id": "req-1"},
            ),
            endpoint=self.endpoint.endpoint,
            response_handle=response_handle,
        )
        scope_key = self.route.control_scope_key
        binding = TurnDeliveryBinding.from_envelope(envelope, control_scope_key=scope_key)
        continuation = TurnContinuation(
            turn_id="turn-1",
            opening_event=envelope.event,
            delivery_binding=binding,
            program=channel_turn_program(envelope.event, core_mode="default", max_output_tokens=64),
            correlation_id="req-1",
            control_scope_key=scope_key,
            turn_settings_snapshot={"think_level": "balanced"},
        )
        self.core.state.active_turns["turn-1"] = continuation
        self.core.state.turn_scopes["turn-1"] = scope_key
        self.core.state.active_turn_id = "turn-1"
        self.core.state.resident_drained_event.clear()
        self.endpoint.queue_stream_update(
            ChannelStreamUpdate(kind="text_delta", text="hello"),
            response_handle=response_handle,
        )
        task = asyncio.create_task(asyncio.sleep(10))
        self.core.state.turn_tasks["turn-1"] = task
        self.memory_service.begin_l1_turn("turn-1", user_text="hello")
        self.memory_service.upsert_l1_assistant(
            "turn-1",
            LLMMessageIR(
                role=MessageRole.ASSISTANT,
                parts=(
                    TextPartIR("checking the runtime"),
                    new_tool_call(call_id="call_1", name="shell", args={"cmd": "date"}),
                ),
                semantic_kind=L1MessageKind.ASSISTANT_TOOL_CALL,
            ),
        )
        self.memory_service.append_l1_tool_result(
            "turn-1",
            ToolResultIR(
                call_id="call_1",
                name="shell",
                content="shell result before interrupt",
            ),
        )
        self.memory_service.upsert_l1_assistant(
            "turn-1",
            LLMMessageIR(
                role=MessageRole.ASSISTANT,
                parts=(
                    TextPartIR("starting an incomplete tool batch"),
                    new_tool_call(call_id="call_incomplete", name="shell", args={"cmd": "sleep 10"}),
                ),
                semantic_kind=L1MessageKind.ASSISTANT_TOOL_CALL,
            ),
        )
        with self.assertRaises(L1TurnProtocolError):
            self.memory_service.append_l1_tool_result(
                "turn-1",
                ToolResultIR(
                    call_id="orphan_call",
                    name="shell",
                    content="orphan tool result should not be committed",
                ),
            )
        continuation.tool_observations.append(
            ToolObservation(tool_name="shell", ok=True, summary="shell result before interrupt")
        )
        continuation.emitted_reply_texts.append("I found a runtime clue before interruption.")

        handle = _BlockingInterruptHandle()
        self.core.context.execution_runtime.register_interrupt_handle("turn-1", handle)
        try:
            interrupted = await asyncio.wait_for(self.core.turn_manager.interrupt_active_turn(), timeout=2)
            self.assertEqual(handle.calls, 0)
        finally:
            self.core.context.execution_runtime.release_interrupt_handle("turn-1", handle)

        self.assertTrue(interrupted)
        self.assertTrue(continuation.interrupted)
        self.assertNotIn(id(response_handle), self.endpoint._stream_sessions)
        closed = self.memory_service.l1_store.turns.get("turn-1")
        self.assertEqual(closed.state, L1TurnState.INTERRUPTED)
        self.assertEqual(len(self.memory_service.l1_store.items), 1)
        transcript = self.memory_service.l1_store.items[-1]
        self.assertEqual([message.role for message in transcript], ["user", "assistant", "tool", "assistant"])
        self.assertEqual([message.kind for message in transcript], [
            L1MessageKind.USER_REQUEST,
            L1MessageKind.ASSISTANT_TOOL_CALL,
            L1MessageKind.TOOL_RESULT,
            L1MessageKind.ASSISTANT_REPLY,
        ])
        self.assertEqual(transcript[0].content, "hello")
        self.assertEqual(transcript[1].tool_calls[0]["id"], "call_1")
        self.assertEqual(transcript[2].tool_call_id, "call_1")
        self.assertEqual(transcript[2].content, "shell result before interrupt")
        committed_text = "\n".join(message.content for message in transcript)
        self.assertNotIn("turn_checkpoint", committed_text)
        self.assertNotIn("call_incomplete", json.dumps([message.tool_calls for message in transcript], ensure_ascii=False))
        self.assertNotIn("orphan tool result", committed_text)
        with self.assertRaises(asyncio.CancelledError):
            await task

    async def test_claude_scoped_reminders_are_committed_once_after_each_closed_round(self) -> None:
        from pal.llm.ir import InstructionScopeIR, WireShape
        from pal.llm.shapes.base import ShapeContext
        from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
        from pal.shared import PromptAssemblyContext
        original = self.llm_runtime._endpoint_facts
        self.llm_runtime._endpoint_facts = lambda **kw: {**original(**kw), "supports_turn_scoped_instructions": True}
        envelope = self._make_channel_envelope(turn_id="claude-scope", request_id="req")
        continuation = TurnContinuation("claude-scope", iter(()), "req", opening_event=envelope.event)
        self.memory_service.begin_l1_turn("claude-scope", user_text="first question")
        assembly = PromptAssemblyContext(event=envelope.event, core_mode="default")
        continuation.finalization_only = True
        continuation.finalization_reason = "First scoped reminder."
        preflight = self.core.turn_executor.build_turn_prompt(continuation, assembly, max_output_tokens=128)
        self.assertTrue(any(m.instruction_scope == InstructionScopeIR.NEXT_USER_MESSAGE for m in preflight.messages))
        self.assertFalse(any(m.instruction_scope == InstructionScopeIR.NEXT_USER_MESSAGE for m in self.memory_service.active_l1_turn("claude-scope").messages))
        continuation.llm_round_index = 1
        first = self.core.turn_executor.build_turn_prompt(continuation, assembly, max_output_tokens=128, commit_scoped_instruction=True)
        initial = next(m for m in first.messages if m.instruction_scope == InstructionScopeIR.NEXT_USER_MESSAGE)
        continuation.finalization_reason = "Do not rewrite the submitted reminder."
        repeated = self.core.turn_executor.build_turn_prompt(continuation, assembly, max_output_tokens=128, commit_scoped_instruction=True)
        self.assertEqual(initial, next(m for m in repeated.messages if m.message_id == initial.message_id))
        call = new_tool_call(call_id="probe", name="probe", args={})
        self.memory_service.upsert_l1_assistant("claude-scope", LLMMessageIR(MessageRole.ASSISTANT, (call,)))
        self.memory_service.append_l1_tool_result("claude-scope", ToolResultIR(call_id=call.call_id, name=call.name, content="real result"))
        continuation.llm_round_index = 2
        continuation.finalization_reason = "Second scoped reminder."
        second = self.core.turn_executor.build_turn_prompt(continuation, assembly, max_output_tokens=128, commit_scoped_instruction=True)
        ctx = ShapeContext(WireShape.ANTHROPIC_MESSAGES, "claude", "claude-opus-5-5", "anthropic", "https://api.anthropic.com")
        codec = AnthropicMessagesCodec()
        a, b = codec.encode(first, ctx), codec.encode(second, ctx)
        self.assertEqual(a.payload["messages"], b.payload["messages"][:len(a.payload["messages"])])
        self.assertEqual([m["role"] for m in b.payload["messages"][-3:]], ["assistant", "user", "system"])
        self.memory_service.upsert_l1_assistant("claude-scope", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("answer"),)))
        self.memory_service.settle_l1_turn("claude-scope")
        self.memory_service.begin_l1_turn("claude-next", user_text="next question")
        successor = TurnContinuation("claude-next", iter(()), "next")
        prompt = self.core.turn_executor.build_turn_prompt(successor, assembly, max_output_tokens=128)
        self.assertEqual(2, len([m for m in prompt.messages if m.instruction_scope == InstructionScopeIR.NEXT_USER_MESSAGE]))
        self.llm_runtime._endpoint_facts = original
        switched = self.core.turn_executor.build_turn_prompt(successor, assembly, max_output_tokens=128)
        self.assertFalse(any(m.instruction_scope == InstructionScopeIR.NEXT_USER_MESSAGE for m in switched.messages))

    async def test_suffix_reminder_does_not_create_l1_control_records(self) -> None:
        from pal.llm.shapes.base import ShapeContext
        from pal.llm.shapes.openai_response import OpenAIResponseCodec
        from pal.llm.ir import WireShape
        from pal.shared import PromptAssemblyContext
        from pal.llm.cache_wire import boundary_at
        from pal.llm.prompt_cache import PromptCacheCoordinator
        original = self.llm_runtime._endpoint_facts
        self.llm_runtime._endpoint_facts = lambda **kw: {**original(**kw), "supports_suffix_instructions": True}
        envelope = self._make_channel_envelope(turn_id="suffix", request_id="suffix-req")
        continuation = TurnContinuation(turn_id="suffix", opening_event=envelope.event, program=iter(()), correlation_id="suffix-req")
        self.memory_service.begin_l1_turn("suffix", user_text="request")
        assembly = PromptAssemblyContext(event=envelope.event, core_mode="default")
        continuation.finalization_only = True
        continuation.finalization_reason = "First temporary instruction."
        first = self.core.turn_executor.build_turn_prompt(continuation, assembly, max_output_tokens=128)
        self.assertIn("First temporary instruction.", first.request_instructions)
        self.assertFalse(any(str(k).startswith("runtime:") for k in self.memory_service.active_l1_turn("suffix").metadata["prompt_context_state"]["sources"]))
        continuation.finalization_only = True
        continuation.finalization_reason = "Finish from existing evidence only."
        second = self.core.turn_executor.build_turn_prompt(continuation, assembly, max_output_tokens=128)
        self.assertNotEqual(first.request_instructions, second.request_instructions)
        self.assertIn("Finish from existing evidence only.", second.request_instructions)
        ctx = ShapeContext(WireShape.OPENAI_RESPONSE, "endpoint", "gpt-6.2-sol", provider_id="openai", base_url="https://api.openai.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}})
        codec = OpenAIResponseCodec()
        a, b = codec.encode(first, ctx), codec.encode(second, ctx)
        self.assertEqual(a.payload["input"], b.payload["input"])
        co = PromptCacheCoordinator()
        plan_a, plan_b = co.plan(first, ctx, a), co.plan(second, ctx, b)
        self.assertEqual(plan_a.breakpoints, plan_b.breakpoints)
        point = plan_a.breakpoints[-1]
        self.assertEqual(boundary_at(a, point.message_id, point.path), boundary_at(b, point.message_id, point.path))
        self.memory_service.upsert_l1_assistant("suffix", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("first answer"),)))
        self.memory_service.settle_l1_turn("suffix")
        self.memory_service.begin_l1_turn("suffix-next", user_text="next request")
        next_turn = TurnContinuation("suffix-next", iter(()), "next-req", opening_event=envelope.event)
        next_turn.finalization_only = True
        next_turn.finalization_reason = "A fresh suffix for another turn."
        successor = self.core.turn_executor.build_turn_prompt(next_turn, assembly, max_output_tokens=128)
        wire = codec.encode(successor, ctx)
        self.assertEqual(a.payload["input"], wire.payload["input"][:len(a.payload["input"])])
        self.assertIn("first answer", str(wire.payload["input"]))
        self.assertIn("next request", str(wire.payload["input"]))

    async def test_stop_after_batch_cancels_only_optional_recovery_generation(self) -> None:
        from pal.llm.ir import LLMRequestIR, GenerationPolicyIR
        entered, cancelled = asyncio.Event(), asyncio.Event()
        async def generate(request, **options):
            entered.set()
            try:
                await asyncio.Future()
            finally:
                cancelled.set()
            yield  # async generator
        self.llm_runtime.generate = generate
        parent = TurnContinuation("parent-recovery", iter(()), "req")
        parent.accepted_tool_batch_open = True
        self.core.state.active_turns[parent.turn_id] = parent
        self.core.state.active_turn_id = parent.turn_id
        request = LLMRequestIR(messages=(), tools=(), policy=GenerationPolicyIR(max_output_tokens=16), metadata={"parent_turn_id": parent.turn_id})
        task = asyncio.create_task(self.core.control_runtime.generate(request))
        try:
            await asyncio.wait_for(entered.wait(), timeout=5)
            self.assertTrue(await self.core.turn_manager.interrupt_active_turn())
            with self.assertRaisesRegex(RuntimeError, "Recovery generation stopped"):
                await asyncio.wait_for(task, timeout=5)
            self.assertTrue(cancelled.is_set())
            self.assertTrue(parent.accepted_tool_batch_open)
            self.assertFalse(parent.interrupted)
        finally:
            if not task.done():
                task.cancel()
            self.core.state.active_turns.pop(parent.turn_id, None)
            self.core.state.active_turn_id = None

    async def test_interrupt_drains_entire_accepted_tool_batch_without_next_llm(self) -> None:
        from pal.llm.contracts import LLMGenerationResult
        from pal.llm.ir import LLMResponseIR
        from pal.shared import LLMFinishReason
        from pal.shared.tool_protocol import ToolExecutionResult

        envelope = self._make_channel_envelope(turn_id="drain-batch", request_id="drain-req")
        calls = tuple(new_tool_call(call_id=f"batch-{i}", name="probe", args={}) for i in range(2))
        entered, release = asyncio.Event(), asyncio.Event()
        generations, executed = [], []

        def generate(request, **options):
            generations.append(request)
            assert len(generations) == 1, "interrupt must suppress the next LLM request"
            return LLMGenerationResult(response=LLMResponseIR(
                LLMMessageIR(MessageRole.ASSISTANT, calls), LLMFinishReason.TOOL_CALLS))

        async def execute(call, **options):
            executed.append(call.call_id)
            if call.call_id == "batch-0":
                entered.set()
                await release.wait()
            return ToolExecutionResult(name=call.name, ok=True, llm_text=f"real result {call.call_id}", call_id=call.call_id)

        self.llm_runtime._generate_response = generate
        self.core.turn_executor._execute_tool_async = execute
        continuation = TurnContinuation(
            turn_id="drain-batch", opening_event=envelope.event,
            delivery_binding=TurnDeliveryBinding.from_envelope(envelope, control_scope_key=self.route.control_scope_key),
            program=channel_turn_program(envelope.event, core_mode="default", max_output_tokens=64),
            correlation_id="drain-req", control_scope_key=self.route.control_scope_key)
        task = asyncio.create_task(self.core.run_turn_continuation_async(continuation))
        try:
            await asyncio.wait_for(entered.wait(), timeout=5)
            self.assertTrue(continuation.accepted_tool_batch_open)
            self.assertTrue(await self.core.turn_manager.interrupt_active_turn())
            self.assertTrue(await self.core.turn_manager.interrupt_active_turn())
            self.assertFalse(task.done())
            self.assertFalse(continuation.interrupted)
        finally:
            release.set()
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, timeout=5)
        self.assertEqual(executed, ["batch-0", "batch-1"])
        self.assertEqual(len(generations), 1)
        closed = self.memory_service.l1_store.turns.get("drain-batch")
        self.assertEqual(closed.state, L1TurnState.INTERRUPTED)
        self.assertEqual([c.call_id for m in closed.messages for c in m.tool_calls], executed)
        self.assertEqual([part.call_id for m in closed.messages for part in m.parts if isinstance(part, ToolResultIR)], executed)

    async def test_unhandled_turn_exception_commits_aborted_checkpoint(self) -> None:
        envelope = self._make_channel_envelope(
            turn_id="turn-aborted",
            request_id="req-aborted",
            text="please do the thing",
        )

        def _crashing_program():
            if False:
                yield None
            raise RuntimeError("boom")

        continuation = TurnContinuation(
            turn_id="turn-aborted",
            opening_event=envelope.event,
            delivery_binding=TurnDeliveryBinding.from_envelope(
                envelope, control_scope_key=self.route.control_scope_key
            ),
            program=_crashing_program(),
            correlation_id="req-aborted",
            control_scope_key=self.route.control_scope_key,
            turn_settings_snapshot={"think_level": "balanced"},
        )

        with self.assertRaises(RuntimeError):
            await self.core.run_turn_continuation_async(continuation)

        self.assertEqual(len(self.memory_service.l1_store.items), 1)
        turn = self.memory_service.l1_store.turns.get("turn-aborted")
        self.assertEqual(turn.state, L1TurnState.ABORTED)
        self.assertEqual(turn.metadata["settlement_reason"], "RuntimeError: boom")
        self.assertEqual(turn.messages[0].semantic_kind, L1MessageKind.USER_REQUEST)

    async def test_hard_interrupt_deduplicates_concurrent_execution_cancellation(self) -> None:
        response_handle = ResponseHandle(
            endpoint_id="socket_main",
            reply_target={"session_id": "sess-1", "request_id": "req-1"},
        )
        envelope = ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.USER_MESSAGE,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "hello", "session_id": "sess-1", "request_id": "req-1"},
            ),
            endpoint=self.endpoint.endpoint,
            response_handle=response_handle,
        )
        scope_key = self.route.control_scope_key
        binding = TurnDeliveryBinding.from_envelope(envelope, control_scope_key=scope_key)
        continuation = TurnContinuation(
            turn_id="turn-2",
            opening_event=envelope.event,
            delivery_binding=binding,
            program=channel_turn_program(envelope.event, core_mode="default", max_output_tokens=64),
            correlation_id="req-2",
            control_scope_key=scope_key,
            turn_settings_snapshot={"think_level": "balanced"},
        )
        self.core.state.active_turns["turn-2"] = continuation
        self.core.state.turn_scopes["turn-2"] = scope_key
        self.core.state.active_turn_id = "turn-2"
        self.core.state.resident_drained_event.clear()
        task = asyncio.create_task(asyncio.sleep(10))
        self.core.state.turn_tasks["turn-2"] = task
        handle = _BlockingInterruptHandle()
        self.core.context.execution_runtime.register_interrupt_handle("turn-2", handle)

        first = asyncio.create_task(self.core.turn_manager.interrupt_active_turn(reason="reset"))
        await handle.started.wait()
        second = asyncio.create_task(self.core.turn_manager.interrupt_active_turn(reason="reset"))
        await asyncio.sleep(0)

        self.assertEqual(handle.calls, 1)
        handle.release.set()

        self.assertTrue(await first)
        self.assertTrue(await second)
        self.assertIsNone(self.core.state.resident_interrupt_task)
        self.assertIsNone(self.core.state.resident_interrupting_turn_id)
        with self.assertRaises(asyncio.CancelledError):
            await task

    async def test_same_scope_user_turns_are_serialized_through_global_queue(self) -> None:
        first_started = asyncio.Event()
        first_release = asyncio.Event()
        second_started = asyncio.Event()
        second_release = asyncio.Event()
        started: list[str] = []

        async def _blocking_turn(channel_envelope):
            turn_id = channel_envelope.event.event_id
            started.append(turn_id)
            if turn_id == "turn-queue-1":
                first_started.set()
                await first_release.wait()
            if turn_id == "turn-queue-2":
                second_started.set()
                await second_release.wait()
            return None

        self.core.process_channel_turn_async = _blocking_turn  # type: ignore[method-assign]
        first = self._make_channel_envelope(turn_id="turn-queue-1", request_id="req-queue-1")
        second = self._make_channel_envelope(turn_id="turn-queue-2", request_id="req-queue-2")

        await self.core.schedule_channel_turn_async(first)
        await asyncio.wait_for(first_started.wait(), timeout=1.0)
        await self.core.schedule_channel_turn_async(second)

        self.assertEqual(self.core.state.active_turn_id, "turn-queue-1")
        self.assertEqual(len(self.core.state.pending_channel_turns), 1)
        self.assertNotIn("turn-queue-2", self.core.state.turn_tasks)
        # Queuing must not emit working_stop: turn-queue-1 is still running,
        # so its typing status must stay up while turn-queue-2 waits.
        self.assertNotIn("working_stop", [item.kind for item in self.endpoint.status_outbox])

        first_task = self.core.state.turn_tasks["turn-queue-1"]
        first_release.set()
        await asyncio.wait_for(first_task, timeout=1.0)
        await self.core.drain_once_async()
        await asyncio.wait_for(second_started.wait(), timeout=1.0)

        self.assertEqual(started, ["turn-queue-1", "turn-queue-2"])
        self.assertEqual(self.core.state.active_turn_id, "turn-queue-2")
        self.assertEqual(len(self.core.state.pending_channel_turns), 0)
        self.assertIn("turn-queue-2", self.core.state.turn_tasks)
        self.assertTrue(any(item.kind == "typing_start" for item in self.endpoint.status_outbox))

        second_task = self.core.state.turn_tasks["turn-queue-2"]
        second_release.set()
        await asyncio.wait_for(second_task, timeout=1.0)
        await asyncio.sleep(0)
        self.assertIsNone(self.core.state.active_turn_id)
        self.assertTrue(self.core.state.resident_drained_event.is_set())

    async def test_different_scopes_share_single_personality_turn_queue(self) -> None:
        first_started = asyncio.Event()
        second_started = asyncio.Event()
        first_release = asyncio.Event()
        second_release = asyncio.Event()
        started: list[str] = []

        async def _blocking_turn(channel_envelope):
            turn_id = channel_envelope.event.event_id
            started.append(turn_id)
            if turn_id == "turn-scope-1":
                first_started.set()
                await first_release.wait()
            if turn_id == "turn-scope-2":
                second_started.set()
                await second_release.wait()
            return None

        self.core.process_channel_turn_async = _blocking_turn  # type: ignore[method-assign]
        first = self._make_channel_envelope(turn_id="turn-scope-1", request_id="req-scope-1", session_id="sess-1")
        second = self._make_channel_envelope(turn_id="turn-scope-2", request_id="req-scope-2", session_id="sess-2")

        await self.core.schedule_channel_turn_async(first)
        await self.core.schedule_channel_turn_async(second)
        await asyncio.wait_for(first_started.wait(), timeout=1.0)

        self.assertEqual(self.core.state.active_turn_id, "turn-scope-1")
        self.assertEqual(len(self.core.state.pending_channel_turns), 1)
        self.assertNotIn("turn-scope-2", self.core.state.turn_tasks)

        first_task = self.core.state.turn_tasks["turn-scope-1"]
        first_release.set()
        await asyncio.wait_for(first_task, timeout=1.0)
        await self.core.drain_once_async()
        await asyncio.wait_for(second_started.wait(), timeout=1.0)
        self.assertEqual(started, ["turn-scope-1", "turn-scope-2"])
        self.assertEqual(self.core.state.active_turn_id, "turn-scope-2")

        second_task = self.core.state.turn_tasks["turn-scope-2"]
        second_release.set()
        await asyncio.wait_for(second_task, timeout=1.0)

    async def test_interrupt_bypasses_global_pending_turn_queue(self) -> None:
        first_started = asyncio.Event()
        release = asyncio.Event()

        async def _blocking_turn(channel_envelope):
            first_started.set()
            await release.wait()
            return None

        self.core.process_channel_turn_async = _blocking_turn  # type: ignore[method-assign]
        first = self._make_channel_envelope(turn_id="turn-interrupt-1", request_id="req-interrupt-1")
        second = self._make_channel_envelope(turn_id="turn-interrupt-2", request_id="req-interrupt-2")

        await self.core.schedule_channel_turn_async(first)
        await asyncio.wait_for(first_started.wait(), timeout=1.0)
        await self.core.schedule_channel_turn_async(second)
        first_task = self.core.state.turn_tasks["turn-interrupt-1"]

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="interrupt_turn",
                target_scope="runtime",
                route=self.route,
            )
        )

        self.assertTrue(self.endpoint.has_queued_replies())
        self.assertEqual(self.endpoint.outbox[-1].text, "Interrupted the current turn.")
        await asyncio.sleep(0)
        self.assertTrue(first_task.done())

        release.set()
        if "turn-interrupt-2" in self.core.state.turn_tasks:
            await asyncio.wait_for(self.core.state.turn_tasks["turn-interrupt-2"], timeout=1.0)

    async def test_interrupt_from_other_scope_targets_current_personality_turn(self) -> None:
        first_started = asyncio.Event()
        release = asyncio.Event()

        async def _blocking_turn(channel_envelope):
            first_started.set()
            await release.wait()
            return None

        self.core.process_channel_turn_async = _blocking_turn  # type: ignore[method-assign]
        running = self._make_channel_envelope(
            turn_id="turn-global-interrupt",
            request_id="req-global-interrupt",
            session_id="sess-1",
        )
        other_route = ControlRoute(
            endpoint_id="socket_main",
            channel_kind="socket",
            reply_target={"session_id": "sess-2", "request_id": "req-interrupt-other"},
            control_scope_key="socket:socket_main:sess-2",
            correlation_id="req-interrupt-other",
        )

        await self.core.schedule_channel_turn_async(running)
        await asyncio.wait_for(first_started.wait(), timeout=1.0)
        running_task = self.core.state.turn_tasks["turn-global-interrupt"]

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="interrupt_turn",
                target_scope="runtime",
                route=other_route,
            )
        )

        self.assertTrue(self.endpoint.has_queued_replies())
        self.assertEqual(self.endpoint.outbox[-1].text, "Interrupted the current turn.")
        await asyncio.sleep(0)
        self.assertTrue(running_task.done())
        release.set()

    async def test_reset_preserves_and_resumes_global_pending_turn_queue(self) -> None:
        first_started = asyncio.Event()
        release = asyncio.Event()

        async def _blocking_turn(channel_envelope):
            first_started.set()
            await release.wait()
            return None

        self.core.process_channel_turn_async = _blocking_turn  # type: ignore[method-assign]
        first = self._make_channel_envelope(turn_id="turn-reset-1", request_id="req-reset-1")
        second = self._make_channel_envelope(turn_id="turn-reset-2", request_id="req-reset-2")

        await self.core.schedule_channel_turn_async(first)
        await asyncio.wait_for(first_started.wait(), timeout=1.0)
        await self.core.schedule_channel_turn_async(second)
        self.assertEqual(len(self.core.state.pending_channel_turns), 1)

        request = PendingControlRequest(
            request_id="reset_test",
            request_kind="reset_confirm",
            control_scope_key=self.route.control_scope_key,
            route=self.route,
            expires_at=datetime(2999, 1, 1, tzinfo=timezone.utc),
        )
        self.core.control_runtime.requests.put(request)

        await self.core.handle_control_action_async(
            ControlAction(
                action_kind="reset_memory",
                target_scope="memory",
                args={"request_id": request.request_id},
                route=self.route,
            )
        )

        self.assertEqual(len(self.core.state.pending_channel_turns), 0)
        self.assertIn("turn-reset-2", self.core.state.turn_tasks)
        release.set()
        await asyncio.wait_for(self.core.state.turn_tasks["turn-reset-2"], timeout=1.0)


class TelegramControlBoundaryTests(unittest.IsolatedAsyncioTestCase):
    async def test_candidate_items_render_body_and_native_inline_keyboard(self):
        from types import SimpleNamespace
        from unittest.mock import AsyncMock
        from pal.control.contracts import InteractionItemSpec
        route = ControlRoute("telegram_main", "telegram", {"chat_id": "100", "user_id": "42"})
        preview = InteractionButtonSpec("Preview", "control.action.dispatch", {
            "action_kind": "memory_candidate_decision", "target_scope": "memory",
            "target_id": "mr_test", "args": {"decision": "view", "revision": "1", "candidate_id": "c1"}})
        spec = InteractionMessageSpec("mr_test", "memory_candidate_approval", route,
            "Memory proposals: 1 pending", revision="1", items=(InteractionItemSpec(
                "c1", "API preference", "Prefer explicit APIs.", "Pending", ((preview,),)),))
        bot = SimpleNamespace(send_message=AsyncMock(return_value=SimpleNamespace(message_id=10)))
        self.endpoint.application = SimpleNamespace(bot=bot)
        await self.endpoint._open_or_update_interaction_async(
            ResponseHandle("telegram_main", route.reply_target), spec=spec, allow_update=False)
        sent = bot.send_message.call_args.kwargs
        self.assertIn(r"Prefer explicit APIs\.", sent["text"])
        self.assertEqual(sent["parse_mode"], "MarkdownV2")
        button = sent["reply_markup"].inline_keyboard[0][0]
        self.assertEqual(button.text, "Preview")
        token = button.callback_data.rsplit(":", 1)[-1]
        result = self.endpoint.interaction_result_from_token("mr_test", token)
        self.assertEqual(result.action_args["args"]["candidate_id"], "c1")

    async def asyncSetUp(self) -> None:
        self.runtime_root = Path(tempfile.mkdtemp(prefix="pal_tg_control_test_"))
        self.endpoint = TelegramChannelEndpoint(
            endpoint=EndpointConfig(
                endpoint_id="telegram_main",
                channel_kind="telegram",
                binding_key="user:42",
                send_policy={},
            ),
            runtime_root=self.runtime_root,
            bot_token="token",
        )

    async def test_field_reply_survives_projection_restore_and_never_becomes_chat(self):
        from types import SimpleNamespace
        from unittest.mock import AsyncMock
        from pal.control.contracts import InteractionInputSpec
        from pal.control.presentation import interaction_projection
        # The provider initializes its durable store without needing network access.
        store = self.endpoint._interaction_store
        self.assertIsNotNone(store)
        route = ControlRoute("telegram_main", "telegram", {"chat_id": "100", "user_id": "42"})
        submit = InteractionButtonSpec("保存", "control.action.dispatch",
            {"action_kind": "memory_candidate_decision", "args": {"revision": "1", "decision": "save"}})
        spec = InteractionMessageSpec("mr_test", "memory_candidate_approval", route,
            "edit", revision="1", inputs=(InteractionInputSpec("value", "正文", "old", submit),))
        self.endpoint._remember_interaction(spec, {"chat_id": 100, "message_id": 10})
        token = interaction_projection(spec)[0]["inputs"][0]["submit"]["token"]
        store.put_input(100, 11, {"interaction_id": "mr_test", "token": token,
            "input_id": "value", "owner_user_id": "42", "thread_id": None})
        self.endpoint._interactive_messages.clear()
        value = "def f():\n    return 1\n"
        message = SimpleNamespace(chat=SimpleNamespace(id=100), from_user=SimpleNamespace(id=42),
            message_id=12, message_thread_id=None, text=value, reply_to_message=SimpleNamespace(message_id=11))
        update = SimpleNamespace(effective_message=message)
        results = []
        self.endpoint.emit_interaction_result = lambda result, **kwargs: results.append(result)
        self.endpoint.application = SimpleNamespace(bot=SimpleNamespace(send_message=AsyncMock()))
        self.assertTrue(await self.endpoint._accept_interaction_input(update))
        self.assertEqual(results[0].action_args["args"]["input_values"], {"value": value})
        self.endpoint.forget_interaction_message("mr_test")
        store.set_state("mr_test", "resolved")
        self.assertTrue(await self.endpoint._accept_interaction_input(update))
        self.assertEqual(len(results), 1)

    async def test_callback_query_is_normalized_to_interaction_result(self) -> None:
        self.endpoint._interactive_messages["ctl_panel_1"] = {
            "chat_id": 100,
            "message_id": 12,
            "interaction_kind": "control_panel",
            "expires_at_monotonic": None,
            "actions": {
                "b0": {
                    "action_key": "control.interrupt.run",
                    "action_args": {},
                }
            },
        }

        class _User:
            id = 42

        class _Chat:
            id = 100

        class _Message:
            chat = _Chat()
            message_id = 12
            message_thread_id = None

        class _CallbackQuery:
            data = "ix:ctl_panel_1:b0"
            message = _Message()
            from_user = _User()
            id = "cb-1"

            async def answer(self) -> None:
                return None

        class _Update:
            callback_query = _CallbackQuery()

        payload = await self.endpoint._interaction_result_from_update(_Update())

        self.assertIsNotNone(payload)
        assert payload is not None
        self.assertIsInstance(payload, InteractionResult)
        self.assertEqual(payload.interaction_id, "ctl_panel_1")
        self.assertEqual(payload.action_key, "control.interrupt.run")
        self.assertEqual(payload.trusted_actor, "42")

    async def test_approval_callback_requires_paired_owner_and_ignores_forged_actor(self):
        from types import SimpleNamespace
        from unittest.mock import AsyncMock
        self.endpoint._interactive_messages['sudo-card'] = {
            'chat_id':100, 'message_id':200, 'owner_user_id':'42', 'interaction_kind':'approval_request',
            'actions':{'b0':{'action_key':'control.action.dispatch', 'action_args':{
                'action_kind':'shell_privilege_decision','target_scope':'execution',
                'target_id':'approval','args':{'decision':'accept','trusted_actor':'forged'}}}},
        }
        callback = SimpleNamespace(data='ix:sudo-card:b0',
            message=SimpleNamespace(chat=SimpleNamespace(id=100), message_id=200),
            from_user=SimpleNamespace(id=43), answer=AsyncMock())
        update = SimpleNamespace(callback_query=callback)
        self.assertIsNone(await self.endpoint._interaction_result_from_update(update))
        callback.from_user.id=42
        result=await self.endpoint._interaction_result_from_update(update)
        self.assertEqual(result.trusted_actor,'42')
        callback.message.chat.id=101
        self.assertIsNone(await self.endpoint._interaction_result_from_update(update))

    async def test_callback_query_without_registered_interaction_does_not_fall_through_to_user_message(self) -> None:
        class _User:
            id = 42

        class _Chat:
            id = 100

        class _Message:
            chat = _Chat()
            from_user = _User()
            message_id = 12
            message_thread_id = None
            text = "should not become a user message"

        class _CallbackQuery:
            data = "ix:missing:b0"
            message = _Message()
            from_user = _User()
            id = "cb-2"

            async def answer(self) -> None:
                return None

        class _Update:
            callback_query = _CallbackQuery()
            effective_message = _Message()

        await self.endpoint._on_update(_Update(), None)

        self.assertEqual(self.endpoint.poll(), [])

    async def test_expired_callback_query_edits_message_and_returns_none(self) -> None:
        self.endpoint._interactive_messages["reset_1"] = {
            "chat_id": 100,
            "message_id": 12,
            "interaction_kind": "reset_confirm",
            "expires_at_monotonic": 0.0,
            "actions": {
                "b0": {
                    "action_key": "control.reset.confirm",
                    "action_args": {"request_id": "reset_1"},
                }
            },
        }

        edits: list[dict[str, object]] = []

        class _AppBot:
            async def edit_message_text(self, **kwargs):
                edits.append(dict(kwargs))

        class _App:
            bot = _AppBot()

        self.endpoint.application = _App()

        class _User:
            id = 42

        class _Chat:
            id = 100

        class _Message:
            chat = _Chat()
            message_id = 12
            message_thread_id = None

        class _CallbackQuery:
            data = "ix:reset_1:b0"
            message = _Message()
            from_user = _User()
            id = "cb-expired"

            async def answer(self) -> None:
                return None

        class _Update:
            callback_query = _CallbackQuery()

        payload = await self.endpoint._interaction_result_from_update(_Update())

        self.assertIsNone(payload)
        self.assertNotIn("reset_1", self.endpoint._interactive_messages)
        self.assertEqual(len(edits), 1)
        self.assertEqual(edits[0]["text"], r"This reset request expired\.")
