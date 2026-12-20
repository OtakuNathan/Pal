"""Model selection must preserve replay and cross the idle boundary once."""
from tests.control_factory import replace_llm
from tests.legacy_host import llm_control_presentation as model_interactions
import asyncio
import json
import tempfile
from contextlib import contextmanager
from pal.llm.portable_settings import PortableSettingsSnapshots
from dataclasses import replace
from datetime import datetime, timedelta, timezone
from types import SimpleNamespace
from pathlib import Path
import unittest
from unittest.mock import AsyncMock, patch
import pytest

from pal.control.contracts import ControlAction, ControlCommandInvocation
from pal.control import interactions
from pal.llm.compaction_engine import CompactionRunResult
from pal.llm import EndpointResolver, LLMRuntime
from pal.llm.contracts import generation_result_from_values
from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole,
                        LLMResponseUpdate, LLMResponseDeltaKind, PromptRegionIR, ReplayEnvelope, TextPartIR, WireShape)
from pal.llm.transport import LLMEndpointSpecStaleError
from pal.llm.model_hooks import ModelHook, ModelHookRegistry
from pal.llm.runtime import LLMRequestPreparationError
from pal.llm.projection_contracts import AttemptKey, HistoryCursor, OwnerFence
from pal.llm.projection_session import HistoryView
from pal.llm.shapes.openai_response import OpenAIResponseCodec
from pal.memory.contracts import MemoryCompactResult
from tests import test_control_plane as control_fixture
from tests.test_runtime_compaction import _valid_pal_payload


def endpoint(name="a", model="gpt-5.6-sol", **changes):
    return SimpleNamespace(**{
        "endpoint_id": name, "model_id": model, "display_name": name,
        "provider": "openai", "wire_shape": "openai_response",
        "base_url": "https://api.openai.com/v1", "auth_kind": "api_key_ref",
        "credential_ref": "SHARED_TEST_KEY", "context_window": 100_000,
        "max_output_tokens": 4096, "thinking_levels_blob": ["low", "high"],
        "default_thinking_level": "low", "supports_tools": True,
        "supports_streaming": True, "supports_vision": True,
        "input_modalities_blob": ["text"], "output_modalities_blob": ["text"],
        "priority": 0, "enabled": True, "notes": None,
        "capabilities_blob": {"prompt_cache": {"enabled": False}}, **changes,
    })


class Settings(PortableSettingsSnapshots):
    def __init__(self, active="a"):
        self.active = active
        self.think = {}

    def get(self, key):
        return None

    def set(self, key, value):
        return value

    def get_active_llm_endpoint_id(self):
        return self.active

    def set_active_llm_endpoint_id(self, value):
        self.active = value

    def get_think_level(self, endpoint_id):
        return self.think.get(endpoint_id)

    def set_think_level(self, endpoint_id, level):
        self.think[endpoint_id] = level

    @contextmanager
    def selection_transaction(self):
        previous = self.active, dict(self.think)
        try:
            yield
        except BaseException:
            self.active, self.think = previous
            raise


def reasoning_message(source="a", model="gpt-5.6-sol"):
    return LLMMessageIR(
        MessageRole.ASSISTANT, (TextPartIR("answer"),), message_id="answer",
        prompt_region=PromptRegionIR.SETTLED_HISTORY,
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, source, model, {
            "output": [
                {"id": "r1", "type": "reasoning", "encrypted_content": "opaque-original", "summary": []},
                {"id": "m1", "type": "message", "role": "assistant",
                 "content": [{"type": "output_text", "text": "answer"}]},
            ],
        }),
    )


class TurnSettingsSnapshotTests(unittest.TestCase):
    def test_existing_turn_keeps_its_settings_when_configuration_changes(self):
        source = endpoint()
        settings = Settings()
        runtime = LLMRuntime(EndpointResolver(endpoints=(source,)), settings)
        current = runtime.snapshot_turn_settings()

        runtime.set_think_level("high")
        source.capabilities_blob["prompt_cache"]["enabled"] = True
        following = runtime.snapshot_turn_settings()

        self.assertEqual(current.thinking_levels["a"], "low")
        self.assertEqual(following.thinking_levels["a"], "high")
        self.assertFalse(current.cache_policy["a"]["policy"]["enabled"])
        self.assertTrue(following.cache_policy["a"]["policy"]["enabled"])
        payload = current.to_payload()
        payload["cache_policy_snapshot"]["a"]["policy"]["enabled"] = True
        self.assertFalse(current.cache_policy["a"]["policy"]["enabled"])

    def test_settings_read_failure_prevents_an_empty_turn_snapshot(self):
        runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint(),)), Settings())
        with patch.object(runtime.settings_repository, "get_active_llm_endpoint_id", side_effect=OSError("settings unavailable")):
            with self.assertRaisesRegex(OSError, "settings unavailable"):
                runtime.snapshot_turn_settings()


class ReplayCompatibilityTests(unittest.TestCase):
    def test_renamed_endpoint_can_replay_only_its_original_binding(self):
        from pal.llm.compaction import native_origin
        from pal.llm.replay_compatibility import compatible_replay_bindings

        source = endpoint()
        target = endpoint("OpenAI gpt-5.6-sol openai_response")
        target.capabilities_blob["replay_endpoint_aliases"] = {"a": native_origin(source)}
        old_binding = [source.wire_shape, source.endpoint_id, source.model_id]
        self.assertIn(old_binding, compatible_replay_bindings(target, (target,)))
        reused_id = endpoint("a", model="unrelated")
        self.assertNotIn(old_binding, compatible_replay_bindings(target, (target, reused_id)))
        target.credential_ref = "DIFFERENT"
        self.assertNotIn(old_binding, compatible_replay_bindings(target, (target,)))

    def test_model_command_preserves_full_endpoint_name(self):
        from tests.legacy_host.llm_commands import command_specs
        name = "OpenRouter openai/gpt-6.2-sol openai_response"
        model = next(spec for spec in command_specs() if spec.name == "model")
        for args in ((name,), tuple(name.split())):
            action = model.handler(ControlCommandInvocation(command_name="model", argv=args))
            self.assertEqual(action.args["endpoint_id"], name)

    def test_hooks_cannot_hide_incompatible_original_replay(self):
        target = endpoint("b", "gpt-6-astra")
        runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint(), target)), Settings())
        request = LLMRequestIR(messages=(reasoning_message(),), tools=(),
                               policy=GenerationPolicyIR(max_output_tokens=100))
        for transform in (lambda messages: [replace(m, replay=None) for m in messages],
                          lambda messages: []):
            with self.subTest(transform=transform):
                runtime.model_hooks = ModelHookRegistry({target.model_id: ModelHook(
                    target.model_id, adjust_messages=transform,
                )})
                runtime.model_adapters = runtime._bind_model_adapters(
                    runtime.endpoint_resolver.endpoints, runtime.model_hooks, runtime.provider_response_hooks)
                self.assertTrue(runtime.model_switch_advice("b", request).compact_required)
                with self.assertRaisesRegex(LLMRequestPreparationError, "previous model"):
                    runtime._compile_request(target, request)

    def test_family_codec_replays_original_bytes_without_relabeling(self):
        source, target = endpoint(), endpoint("b", "gpt-5.6-terra")
        message = reasoning_message()
        runtime = LLMRuntime(EndpointResolver(endpoints=(source, target)), Settings())
        request = LLMRequestIR(messages=(message,), tools=(), policy=GenerationPolicyIR(max_output_tokens=100))
        old_plan = runtime.prepare_generation_plan(request)
        old_identity = runtime.endpoint_projection_session("test", plan=old_plan).identity
        advice = runtime.model_switch_advice("b", request)
        # Cross-model control switches hand off even when low-level replay is compatible.
        self.assertTrue(advice.compact_required)
        plan = runtime.prepare_generation_plan(replace(request, metadata={"preferred_endpoint_id": "b"}))
        self.assertIsNotNone(plan)
        session = runtime.endpoint_projection_session("test", plan=plan)
        wire = OpenAIResponseCodec().encode(plan.prepared.request, session._shape_context())
        self.assertEqual(wire.payload["input"][0]["encrypted_content"], "opaque-original")
        self.assertEqual(message.replay.endpoint_id, "a")
        self.assertEqual(session.binding.endpoint_id, "b")
        self.assertNotEqual(session.identity, old_identity)
        session.begin_round(AttemptKey(session.identity, OwnerFence(0), "next"), requires_native=False)
        projected = session.prepare(HistoryView(cursor=HistoryCursor.initial(), messages=(message,)),
                                    request_shell=plan.prepared.request)
        self.assertEqual(json.loads(projected.payload_json)["input"], wire.payload["input"])

    def test_unknown_family_service_credentials_and_changed_source_require_compact(self):
        for change in (
            {"model_id": "gpt-6-astra"}, {"model_id": "gpt-5.6-invented"},
            {"base_url": "https://gateway.test/v1"}, {"credential_ref": "OTHER_KEY"},
            {"auth_kind": "oauth"},
        ):
            with self.subTest(change=change):
                source, target = endpoint(), endpoint("b", "gpt-5.6-luna", **change)
                runtime = LLMRuntime(EndpointResolver(endpoints=(source, target)), Settings())
                advice = runtime.model_switch_advice("b", LLMRequestIR(messages=(reasoning_message(),), tools=(), policy=GenerationPolicyIR(max_output_tokens=100)))
                self.assertTrue(advice.compact_required)
        runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint(model="changed"), endpoint("b", "gpt-5.6-luna"))), Settings())
        self.assertTrue(runtime.model_switch_advice("b", LLMRequestIR(messages=(reasoning_message(),), tools=(), policy=GenerationPolicyIR(max_output_tokens=100))).compact_required)

    def test_missing_selection_or_legacy_fallback_never_routes_to_another_endpoint(self):
        for active in (None, "deleted"):
            runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint(), endpoint("b"))), Settings(active))
            result = runtime._generate_response(LLMRequestIR(messages=(), tools=(), policy=GenerationPolicyIR(max_output_tokens=100), metadata={"endpoint_fallback_policy": "enabled"}))
            self.assertIsNone(runtime.active_endpoint())
            self.assertIn("unavailable", result.text)
        runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint(), endpoint("b"))), Settings())
        self.assertEqual([ep.endpoint_id for ep in runtime._enabled_endpoints_for_preference(endpoint_fallback_policy="enabled")], ["a"])
        self.assertEqual(runtime._enabled_endpoints_for_preference(preferred_endpoint_id="missing"), [])

    def test_selection_write_rolls_back_on_activation_failure(self):
        class BrokenActivation:
            def activate_endpoint(self, name):
                if name == "b":
                    raise RuntimeError("activation failed")
        settings = Settings()
        runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint(), endpoint("b"))), settings,
                             endpoint_invoker=BrokenActivation())
        before = dict(settings.think)
        with self.assertRaises(RuntimeError):
            runtime.apply_model_selection("b", "high")
        self.assertEqual(runtime.active_endpoint_id, "a")
        self.assertEqual(settings.active, "a")
        self.assertEqual(settings.think, before)

    def test_target_budget_requires_compact_but_fixed_prompt_overflow_is_rejected(self):
        target = endpoint("b", context_window=8192, max_output_tokens=1024)
        settings = Settings()
        runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint(), target)), settings)
        history = LLMMessageIR(MessageRole.USER, (TextPartIR("word " * 20_000),),
                               prompt_region=PromptRegionIR.SETTLED_HISTORY)
        request = LLMRequestIR(messages=(history,), tools=(), policy=GenerationPolicyIR(max_output_tokens=100))
        self.assertTrue(runtime.model_switch_advice("b", request).compact_required)
        self.assertNotIn("b", settings.think)
        fixed = replace(history, role=MessageRole.SYSTEM, prompt_region=PromptRegionIR.STABLE_SYSTEM)
        with self.assertRaisesRegex(ValueError, "fixed prompt"):
            runtime.model_switch_advice("b", replace(request, messages=(fixed,)))

    def test_database_rolls_back_both_model_and_thinking_on_activation_failure(self):
        from peewee import SqliteDatabase
        from pal.llm.models import PalRuntimeSettingModel
        from pal.llm.repository import RuntimeSettingRepository

        database = SqliteDatabase(":memory:")
        with database.bind_ctx([PalRuntimeSettingModel]), database.connection_context():
            database.create_tables([PalRuntimeSettingModel])
            settings = RuntimeSettingRepository()
            settings.set_active_llm_endpoint_id("a")
            runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint(), endpoint("b"))), settings)
            class Invoker:
                def activate_endpoint(inner, name):
                    if name == "b":
                        raise RuntimeError("activation failed")
            runtime.endpoint_invoker = Invoker()
            with self.assertRaises(RuntimeError):
                runtime.apply_model_selection("b", "high")
            self.assertEqual(settings.get_active_llm_endpoint_id(), "a")
            self.assertIsNone(settings.get_think_level("b"))
            self.assertEqual(runtime.active_endpoint_id, "a")

    def test_compatible_plan_is_revoked_if_source_metadata_changes(self):
        source, target = endpoint(), endpoint("b", "gpt-5.6-luna")
        runtime = LLMRuntime(EndpointResolver(endpoints=(source, target)), Settings())
        request = LLMRequestIR(messages=(reasoning_message(),), tools=(),
            policy=GenerationPolicyIR(max_output_tokens=100), metadata={"preferred_endpoint_id": "b"})
        plan = runtime.prepare_generation_plan(request)
        self.assertIsNotNone(plan)
        source.credential_ref = "CHANGED"
        self.assertFalse(runtime._plan_is_current(plan, target))
        self.assertIsNone(runtime.prepare_generation_plan(request))

    def test_stale_refresh_retry_stays_on_original_endpoint_in_both_paths(self):
        for stream in (False, True):
            with self.subTest(stream=stream):
                calls = []
                class Invoker:
                    def invoke(inner, endpoint, request, **kwargs):
                        calls.append(endpoint.endpoint_id)
                        if len(calls) == 1:
                            raise LLMEndpointSpecStaleError("refresh needed")
                        return generation_result_from_values(text="ok").response, ()

                    def invoke_updates(inner, endpoint, request, **kwargs):
                        response, _ = inner.invoke(endpoint, request, **kwargs)
                        yield LLMResponseUpdate(response, delta_kind=LLMResponseDeltaKind.STATE)
                runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint(), endpoint("b"))),
                                     Settings(), endpoint_invoker=Invoker())
                runtime.refresh_llm_endpoints = lambda: runtime.set_active_endpoint("b")
                request = LLMRequestIR(messages=(), tools=(), policy=GenerationPolicyIR(max_output_tokens=100))
                if stream:
                    response = list(runtime._iter_stream_updates(request))[-1].response
                else:
                    response = runtime._generate_response(request).response
                self.assertEqual(response.text, "ok")
                self.assertEqual(calls, ["a", "a"])
                self.assertEqual(runtime.active_endpoint_id, "b")


class ModelSwitchControlTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.fixture = control_fixture.PalControlFlowTests()
        await self.fixture.asyncSetUp()
        self.core, self.memory, self.route = self.fixture.core, self.fixture.memory_service, self.fixture.route
        self.settings = Settings()
        self.target = endpoint("b", "gpt-6-astra")
        self.llm = LLMRuntime(EndpointResolver(endpoints=(endpoint(), self.target)), self.settings)
        replace_llm(self.core, self.llm)
        self.memory.begin_l1_turn("old", user_message=LLMMessageIR(MessageRole.USER, (TextPartIR("task"),)))
        self.memory.upsert_l1_assistant("old", reasoning_message())
        self.memory.settle_l1_turn("old")
        self.compact_started = asyncio.Event()
        self.compact_release = asyncio.Event()
        self.compact_release.set()
        self.compact_success = True
        self.compact_calls = []
        self.real_compact = self.core.turn_executor.compaction.run

        async def compact(memory, **kwargs):
            self.compact_calls.append((self.llm.active_endpoint_id, kwargs))
            self.compact_started.set()
            await self.compact_release.wait()
            if not self.compact_success or not kwargs["commit_guard"]():
                return CompactionRunResult(status="error")
            memory.soft_reset()
            return CompactionRunResult(status="compacted", memory_result=MemoryCompactResult(summary="summary"))
        self.core.turn_executor.compaction.run = compact

    async def select(self):
        await self.core.handle_control_action_async(ControlAction(
            action_kind="set_model", target_scope="runtime", route=self.route, args={"endpoint_id": "b"},
        ))
        scope = self.core.state.control_scopes.get(self.route.control_scope_key)
        return scope.pending_requests.get("model_switch") if scope is not None else None

    async def step(self, request, operation, **kwargs):
        await self.core.handle_control_action_async(ControlAction(
            action_kind="model_switch_step", target_scope="runtime", route=self.route,
            args={"request_id": request.request_id, "operation": operation, **kwargs},
        ))

    def replies(self):
        return "\n".join(item.text for item in self.fixture.endpoint.outbox)

    @contextmanager
    def telegram_panel(self):
        from pal.channel.contracts import EndpointConfig, ResponseHandle
        from pal.control.contracts import ControlRoute

        with tempfile.TemporaryDirectory(prefix="pal_model_panel_") as root:
            provider = control_fixture.TelegramChannelEndpoint(
                endpoint=EndpointConfig(endpoint_id="telegram_main", channel_kind="telegram",
                                        binding_key="user:42", send_policy={}),
                runtime_root=Path(root), bot_token="token",
            )
            bot = SimpleNamespace(
                send_message=AsyncMock(return_value=SimpleNamespace(message_id=10)),
                edit_message_text=AsyncMock(),
            )
            provider.application = SimpleNamespace(bot=bot)
            self.route = ControlRoute("telegram_main", "telegram", {"chat_id": 100, "user_id": 42},
                                      control_scope_key="telegram:telegram_main:100:root")
            original = self.core._deliver_control_delivery_async

            async def deliver(delivery, **kwargs):
                if delivery.delivery_kind == "reply":
                    await bot.send_message(chat_id=100, text=delivery.text)
                elif delivery.interaction is not None:
                    if delivery.delivery_kind == "interactive_update":
                        await provider._open_or_update_interaction_async(
                            ResponseHandle("telegram_main", self.route.reply_target),
                            spec=delivery.interaction, allow_update=True,
                        )
                    elif delivery.delivery_kind in {"interactive_resolve", "interactive_expire"}:
                        await provider._resolve_interaction_async(delivery.interaction)
                return True

            self.core._deliver_control_delivery_async = deliver
            try:
                yield provider, bot
            finally:
                self.core._deliver_control_delivery_async = original

    async def open_model_panel(self):
        await self.core.handle_control_action_async(ControlAction(
            action_kind="show_model", target_scope="runtime", route=self.route,
        ))

    async def click(self, provider, action_key, **args):
        panel_id = interactions.control_panel_interaction_id(self.route)
        metadata = provider._restore_interaction(panel_id)
        self.assertIsNotNone(metadata)
        token = next(token for token, spec in metadata["actions"].items()
                     if spec["action_key"] == action_key
                     and all(spec["action_args"].get(key) == expected for key, expected in args.items()))
        result = provider.interaction_result_from_token(panel_id, token)
        self.assertIsNotNone(result)
        result = replace(result, route=self.route)
        action = self.fixture.control_plane.handle_interaction(result)
        self.assertIsNotNone(action)
        await self.core.handle_control_action_async(action)

    async def test_telegram_incompatible_switch_updates_original_panel_through_completion(self):
        with self.telegram_panel() as (provider, bot):
            await self.open_model_panel()
            await self.click(provider, "control.model.set", endpoint_id="b")
            confirmation = bot.edit_message_text.await_args.kwargs
            self.assertIn("reasoning/replay is incompatible", confirmation["text"])
            self.assertEqual([row[0].text for row in confirmation["reply_markup"].inline_keyboard],
                             ["Continue to thinking level", "Back to models"])
            self.assertEqual(self.compact_calls, [])
            await self.click(provider, "control.model.confirm")
            self.assertIn("Select thinking level for b", bot.edit_message_text.await_args.kwargs["text"])
            self.assertEqual(self.compact_calls, [])
            await self.click(provider, "control.model.think", think_level="high")
            self.assertEqual(self.llm.active_endpoint_id, "b")
            self.assertEqual(len(self.compact_calls), 1)
            bot.send_message.assert_awaited_once()
            self.assertTrue(all(call.kwargs["message_id"] == 10
                                for call in bot.edit_message_text.await_args_list))
            self.assertIn("Model updated", bot.edit_message_text.await_args.kwargs["text"])
            self.assertIsNone(bot.edit_message_text.await_args.kwargs["reply_markup"])
            self.assertIsNone(provider._restore_interaction(interactions.control_panel_interaction_id(self.route)))

    async def test_telegram_compatible_switch_and_back_reuse_original_panel(self):
        self.memory.soft_reset()
        with self.telegram_panel() as (provider, bot):
            await self.open_model_panel()
            await self.click(provider, "control.model.set", endpoint_id="b")
            self.assertIn("Compact is not required", bot.edit_message_text.await_args.kwargs["text"])
            await self.click(provider, "control.model.cancel")
            panel = bot.edit_message_text.await_args.kwargs
            self.assertEqual(panel["parse_mode"], "MarkdownV2")
            self.assertIn("Active: *a*", panel["text"])
            self.assertEqual([row[0].text for row in panel["reply_markup"].inline_keyboard],
                             ["> a", "b", "Back"])
            await self.click(provider, "control.model.set", endpoint_id="b")
            await self.click(provider, "control.model.think", think_level="high")
            bot.send_message.assert_awaited_once()
            self.assertEqual(self.compact_calls, [])
            self.assertEqual(self.llm.active_endpoint_id, "b")

    async def test_telegram_expiry_clears_original_panel(self):
        with self.telegram_panel() as (provider, bot):
            await self.open_model_panel()
            await self.click(provider, "control.model.set", endpoint_id="b")
            request = self.core.state.control_scopes[self.route.control_scope_key].pending_requests["model_switch"]
            request.expires_at = (datetime.now(timezone.utc) - timedelta(seconds=1))
            self.core.control_runtime.requests.put(request)
            await self.core.run_until_idle_async()
            self.assertIn("model selection expired", bot.edit_message_text.await_args.kwargs["text"])
            self.assertIsNone(bot.edit_message_text.await_args.kwargs["reply_markup"])
            self.assertIsNone(provider._restore_interaction(interactions.control_panel_interaction_id(self.route)))
            bot.send_message.assert_awaited_once()

    async def test_telegram_single_thinking_choice_clears_original_panel(self):
        self.memory.soft_reset()
        self.target.thinking_levels_blob = ["low"]
        with self.telegram_panel() as (provider, bot):
            await self.open_model_panel()
            await self.click(provider, "control.model.set", endpoint_id="b")
            self.assertEqual(self.llm.active_endpoint_id, "b")
            self.assertIn("Model updated", bot.edit_message_text.await_args.kwargs["text"])
            self.assertIsNone(bot.edit_message_text.await_args.kwargs["reply_markup"])
            self.assertIsNone(provider._restore_interaction(interactions.control_panel_interaction_id(self.route)))
            bot.send_message.assert_awaited_once()

    async def test_telegram_old_confirmation_callback_cannot_select_thinking_level(self):
        with self.telegram_panel() as (provider, bot):
            await self.open_model_panel()
            await self.click(provider, "control.model.set", endpoint_id="b")
            panel_id = interactions.control_panel_interaction_id(self.route)
            confirmation = provider._restore_interaction(panel_id)
            old_token = next(token for token, spec in confirmation["actions"].items()
                             if spec["action_key"] == "control.model.confirm")
            await self.click(provider, "control.model.confirm")
            self.assertIsNone(provider.interaction_result_from_token(panel_id, old_token))
            self.assertEqual(self.llm.active_endpoint_id, "a")
            self.assertEqual(self.compact_calls, [])

    async def test_telegram_text_submission_also_clears_open_keyboard(self):
        self.memory.soft_reset()
        with self.telegram_panel() as (provider, bot):
            await self.open_model_panel()
            await self.click(provider, "control.model.set", endpoint_id="b")
            request = self.core.state.control_scopes[self.route.control_scope_key].pending_requests["model_switch"]
            await self.step(request, "think", think_level="high")
            self.assertIsNone(provider._restore_interaction(interactions.control_panel_interaction_id(self.route)))
            self.assertIsNone(bot.edit_message_text.await_args.kwargs["reply_markup"])
            self.assertIn("Model updated", bot.send_message.await_args.kwargs["text"])

    async def test_telegram_cancelled_compact_cannot_overwrite_returned_model_list(self):
        self.compact_release.clear()
        with self.telegram_panel() as (provider, bot):
            await self.open_model_panel()
            await self.click(provider, "control.model.set", endpoint_id="b")
            await self.click(provider, "control.model.confirm")
            request = self.core.state.control_scopes[self.route.control_scope_key].pending_requests["model_switch"]
            panel_id = interactions.control_panel_interaction_id(self.route)
            task = asyncio.create_task(self.step(
                request, "think", think_level="high", interaction_origin="button",
                interaction_id=panel_id, interaction_kind="control_panel",
            ))
            try:
                await asyncio.wait_for(self.compact_started.wait(), timeout=5)
                await self.step(request, "cancel", interaction_origin="button",
                                interaction_id=panel_id, interaction_kind="control_panel")
                returned = provider._restore_interaction(panel_id)
                panel = bot.edit_message_text.await_args.kwargs
                self.assertEqual(panel["parse_mode"], "MarkdownV2")
                self.assertIn("Active: *a*", panel["text"])
                self.assertEqual([row[0].text for row in panel["reply_markup"].inline_keyboard],
                                 ["> a", "b", "Back"])
            finally:
                self.compact_release.set()
                await task
            self.assertEqual(provider._restore_interaction(panel_id), returned)
            self.assertEqual(self.llm.active_endpoint_id, "a")
            self.assertFalse(self.core._compaction_gate_active())

    async def test_telegram_stale_selection_does_not_clear_new_draft(self):
        with self.telegram_panel() as (provider, bot):
            await self.open_model_panel()
            await self.click(provider, "control.model.set", endpoint_id="b")
            panel_id = interactions.control_panel_interaction_id(self.route)
            old_request = self.core.state.control_scopes[self.route.control_scope_key].pending_requests["model_switch"]
            await self.click(provider, "control.model.cancel")
            await self.click(provider, "control.model.set", endpoint_id="b")
            current = provider._restore_interaction(panel_id)
            edits = bot.edit_message_text.await_count
            await self.step(old_request, "confirm", interaction_origin="button",
                            interaction_id=panel_id, interaction_kind="control_panel")
            self.assertEqual(bot.edit_message_text.await_count, edits)
            self.assertEqual(provider._restore_interaction(panel_id), current)
            self.assertIn("already consumed", bot.send_message.await_args.kwargs["text"])

    async def _check_button_compact_result(self, *, success):
        from pal.channel.contracts import EndpointConfig, ResponseHandle
        from pal.control import interactions

        self.compact_success = success
        request = await self.select()
        await self.step(request, "confirm")
        with tempfile.TemporaryDirectory(prefix="pal_model_switch_") as root:
            provider = control_fixture.TelegramChannelEndpoint(
                endpoint=EndpointConfig(endpoint_id="telegram_main", channel_kind="telegram",
                                        binding_key="user:42", send_policy={}),
                runtime_root=Path(root), bot_token="token",
            )
            bot = SimpleNamespace(edit_message_text=AsyncMock())
            provider.application = SimpleNamespace(bot=bot)
            spec = model_interactions.model_switch_delivery(request, {}).interaction
            provider._remember_interaction(spec, {"chat_id": 100, "message_id": 10})

            async def deliver(delivery, **kwargs):
                if delivery.interaction is not None:
                    if delivery.delivery_kind == "interactive_update":
                        await provider._open_or_update_interaction_async(
                            ResponseHandle("telegram_main", {"chat_id": 100}),
                            spec=delivery.interaction, allow_update=True,
                        )
                    elif delivery.delivery_kind == "interactive_resolve":
                        await provider._resolve_interaction_async(delivery.interaction)
                return True

            self.core._deliver_control_delivery_async = deliver
            await self.step(request, "think", think_level="high", interaction_origin="button",
                            interaction_id=spec.interaction_id, interaction_kind="control_panel")
            texts = [call.kwargs["text"] for call in bot.edit_message_text.await_args_list]
            self.assertEqual(len(texts), 2, texts)
            self.assertIn("Compacting", texts[0])
            self.assertIn("Model updated" if success else "Model switch failed", texts[-1])
            self.assertIsNone(provider._restore_interaction(spec.interaction_id))
            self.assertEqual(self.llm.active_endpoint_id, "b" if success else "a")

    async def test_button_compact_delivers_final_success(self):
        await self._check_button_compact_result(success=True)

    async def test_button_compact_delivers_final_failure(self):
        await self._check_button_compact_result(success=False)

    async def test_notification_failure_does_not_report_committed_switch_as_failed(self):
        request = await self.select()
        await self.step(request, "confirm")
        observed = []
        async def resume():
            observed.append((self.llm.active_endpoint_id, self.core._compaction_gate_active()))
        self.core._start_next_queued_turn_async = resume
        original = self.core._complete_action_reply_async
        async def reply(action, text):
            if text.startswith("Model updated"):
                raise RuntimeError("delivery unavailable")
            await original(action, text)
        self.core._complete_action_reply_async = reply
        with self.assertRaisesRegex(RuntimeError, "delivery unavailable"):
            await self.step(request, "think", think_level="high")
        self.assertEqual(self.settings.active, "b")
        self.assertEqual(self.settings.think["b"], "high")
        self.assertEqual(observed, [("b", False)])
        self.assertNotIn("Model switch failed", self.replies())
        self.assertNotIn("model_switch", self.core.state.control_scopes[self.route.control_scope_key].pending_requests)

    async def test_confirm_then_think_compacts_on_old_endpoint_before_switching(self):
        request = await self.select()
        self.assertEqual(request.payload["stage"], "confirm")
        await self.step(request, "think", think_level="high")
        self.assertEqual(self.compact_calls, [])
        await self.step(request, "confirm")
        self.assertEqual(self.llm.active_endpoint_id, "a")
        self.assertNotIn("b", self.settings.think)
        await self.step(request, "think", think_level="high")
        self.assertEqual(self.compact_calls[0][0], "a")
        self.assertEqual(self.compact_calls[0][1]["preferred_endpoint_id"], "a")
        self.assertEqual(self.llm.active_endpoint_id, "b", self.replies())
        self.assertEqual(self.settings.think["b"], "high")
        await self.step(request, "think", think_level="high")
        self.assertEqual(len(self.compact_calls), 1)

    async def test_busy_between_menu_and_submission_does_not_switch_or_queue(self):
        request = await self.select()
        await self.step(request, "confirm")
        self.core.state.pending_channel_turns.append(object())
        await self.step(request, "think", think_level="low")
        self.assertEqual(self.llm.active_endpoint_id, "a")
        self.assertEqual(self.compact_calls, [])
        self.assertNotIn("model_switch", self.core.state.control_scopes[self.route.control_scope_key].pending_requests)

    async def test_failure_preserves_history_and_resumes_old_model(self):
        original = self.memory.l1_source_stamp()
        self.compact_success = False
        observed = []
        async def resume():
            observed.append((self.llm.active_endpoint_id, self.core._compaction_gate_active()))
        self.core._start_next_queued_turn_async = resume
        request = await self.select()
        await self.step(request, "confirm")
        await self.step(request, "think", think_level="high")
        self.assertEqual(observed, [("a", False)])
        self.assertEqual(self.memory.l1_source_stamp(), original)

    async def test_gate_holds_new_input_until_target_is_applied(self):
        self.compact_release.clear()
        observed = []
        async def resume():
            observed.append((self.llm.active_endpoint_id, self.core._compaction_gate_active()))
        self.core._start_next_queued_turn_async = resume
        request = await self.select()
        await self.step(request, "confirm")
        task = asyncio.create_task(self.step(request, "think", think_level="high"))
        await asyncio.wait_for(self.compact_started.wait(), timeout=5)
        self.assertTrue(self.core._compaction_gate_active())
        envelope = self.fixture._make_channel_envelope(turn_id="next", request_id="next", text="next question")
        await self.core.schedule_channel_turn_async(envelope)
        self.assertEqual(len(self.core.state.pending_channel_turns), 1)
        self.assertEqual(observed, [])
        self.compact_release.set()
        await task
        self.assertEqual(observed, [("b", False)], self.replies())

    async def test_cancel_during_compact_fences_late_completion(self):
        self.compact_release.clear()
        request = await self.select()
        await self.step(request, "confirm")
        task = asyncio.create_task(self.step(request, "think", think_level="low"))
        await asyncio.wait_for(self.compact_started.wait(), timeout=5)
        await self.step(request, "cancel")
        self.compact_release.set()
        await task
        self.assertEqual(self.llm.active_endpoint_id, "a")
        self.assertFalse(self.core._compaction_gate_active())

    async def test_cancel_before_generation_does_not_start_compact(self):
        request = await self.select()
        await self.step(request, "confirm")
        async def cancel_before_generation(route):
            await self.step(request, "cancel")
        self.core._flush_control_status_async = cancel_before_generation
        await self.step(request, "think", think_level="low")
        self.assertEqual(self.compact_calls, [])
        self.assertEqual(self.llm.active_endpoint_id, "a")
        self.assertFalse(self.core._compaction_gate_active())

    async def test_configuration_change_and_expiry_invalidate_selection(self):
        request = await self.select()
        self.target.credential_ref = "CHANGED"
        await self.step(request, "confirm")
        self.assertIn("configuration changed", self.replies())
        request = await self.select()
        request.expires_at = (datetime.now(timezone.utc) - timedelta(seconds=1))
        await self.step(request, "confirm")
        self.assertEqual(self.compact_calls, [])
        self.assertEqual(self.llm.active_endpoint_id, "a")

    async def test_same_model_compatible_switch_does_not_compact(self):
        self.target.model_id = "gpt-5.6-sol"
        request = await self.select()
        self.assertEqual(request.payload["stage"], "think")
        await self.step(request, "think", think_level="low")
        self.assertEqual(self.compact_calls, [])
        self.assertEqual(self.llm.active_endpoint_id, "b")

    async def test_empty_history_switches_across_providers_without_compact(self):
        self.memory.soft_reset()
        self.target.provider = "another_provider"
        request = await self.select()
        self.assertEqual(request.payload["stage"], "think")
        await self.step(request, "think", think_level="low")
        self.assertEqual(self.llm.active_endpoint_id, "b", self.replies())
        self.assertEqual(self.compact_calls, [])

    async def test_active_turn_and_unfinished_teardown_reject_selection(self):
        with patch.object(self.core.turn_manager, "latest_active_turn_id", return_value="active"):
            self.assertIsNone(await self.select())
        done = asyncio.Event()
        task = asyncio.create_task(done.wait())
        self.core.state.turn_tasks["finishing"] = task
        try:
            self.assertIsNone(await self.select())
            self.assertEqual(self.llm.active_endpoint_id, "a")
        finally:
            done.set()
            await task

    async def test_other_route_cannot_confirm_and_reopening_discards_draft(self):
        request = await self.select()
        other = replace(self.route, control_scope_key="socket:other", endpoint_id="other")
        await self.core.handle_control_action_async(ControlAction(
            action_kind="model_switch_step", target_scope="runtime", route=other,
            args={"request_id": request.request_id, "operation": "confirm"},
        ))
        self.assertEqual(request.payload["stage"], "confirm")
        await self.core.handle_control_action_async(ControlAction(
            action_kind="show_model", target_scope="runtime", route=self.route,
        ))
        await self.step(request, "confirm")
        self.assertEqual(self.compact_calls, [])
        self.assertIn("already consumed", self.replies())

    async def test_apply_failure_reports_committed_summary_and_keeps_old_selection(self):
        request = await self.select()
        await self.step(request, "confirm")
        with patch.object(self.llm, "apply_model_selection", side_effect=RuntimeError("write failed")):
            await self.step(request, "think", think_level="low")
        self.assertEqual(self.llm.active_endpoint_id, "a")
        self.assertEqual(len(self.memory.history.turns), 0)
        self.assertIn("completed Compact remains", self.replies())

    async def test_endpoint_refresh_cancels_compact_before_commit(self):
        original = self.memory.l1_source_stamp()
        self.compact_release.clear()
        request = await self.select()
        await self.step(request, "confirm")
        task = asyncio.create_task(self.step(request, "think", think_level="low"))
        await asyncio.wait_for(self.compact_started.wait(), timeout=5)
        await self.core.handle_control_action_async(ControlAction(
            action_kind="refresh_llm_endpoint", target_scope="runtime", route=self.route,
        ))
        self.compact_release.set()
        await task
        self.assertEqual(self.llm.active_endpoint_id, "a")
        self.assertEqual(self.memory.l1_source_stamp(), original)

    async def test_real_compact_engine_installs_summary_before_model_commit(self):
        calls = []
        class Invoker:
            def invoke(inner, endpoint, request, **kwargs):
                calls.append((endpoint.endpoint_id, request))
                return generation_result_from_values(text=_valid_pal_payload("Keep the task constraints.")).response, ()

            def invoke_updates(inner, endpoint, request, **kwargs):
                from pal.llm.ir import LLMResponseUpdate, LLMResponseDeltaKind
                response, _ = inner.invoke(endpoint, request, **kwargs)
                yield LLMResponseUpdate(response, delta_kind=LLMResponseDeltaKind.STATE)
        self.llm.endpoint_invoker = Invoker()
        self.core.turn_executor.compaction.run = self.real_compact
        request = await self.select()
        await self.step(request, "confirm")
        await self.step(request, "think", think_level="high")
        self.assertEqual(self.llm.active_endpoint_id, "b", self.replies())
        self.assertEqual([name for name, _ in calls], ["a"])
        self.assertIsNotNone(self.memory.l1_store.turns.continuity)
        self.assertNotIn("opaque-original", str(self.memory.history.turns))
        self.assertFalse(self.core._compaction_gate_active())

    async def test_text_commands_follow_the_same_confirmation_steps(self):
        request = await self.select()
        for command in (f"confirm {request.request_id}", f"think {request.request_id} high"):
            action = self.fixture.control_plane.registry.resolve("model").handler(ControlCommandInvocation(
                command_name="model", argv=tuple(command.split()), route=self.route,
            ))
            await self.core.handle_control_action_async(action)
        self.assertEqual(self.llm.active_endpoint_id, "b", self.replies())


# Real native history/model owners. No provider I/O is admitted by advice.
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_model_switch_uses_exact_control_history_without_materializing(native_module, tmp_path, monkeypatch):
    import pytest
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.request_contracts import NativeSwitchPrompt
    from tests.legacy_host.llm_control import LLMControl
    from pal.llm.ir import ReasoningPartIR, InstructionScopeIR
    from pal.llm.compaction import native_origin
    from pal.memory.native_turn_storage import native_turn_table_factory, NativeTurnTable
    from pal.memory.native_selection import NativeSelectedTurn
    from pal.memory.turn_ir import L1TurnStore, L1TurnIR, L1TurnState
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.capabilities import register_with_core as register_memory
    from tests.core_factory import build_core

    if not getattr(native_module, "HISTORY_CONTROL_SELECTION_ENABLED", False) or not getattr(native_module, "MODEL_BUDGET_POLICY_ENABLED", False):
        pytest.skip("native control selection and model budget required")
    source, same, target, small = endpoint(), endpoint("same"), endpoint("b", "gpt-6-astra"), endpoint("small", context_window=8192, max_output_tokens=1024)
    same.capabilities_blob["replay_endpoint_aliases"] = {"a": native_origin(source)}
    host = NativeModelHost(native_module)
    invoker = ShapeEndpointInvoker(credential_resolver=lambda _: "offline-test-only", native_model_host=host,
        native_model_auto=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    settings = Settings()
    runtime = LLMRuntime(EndpointResolver(endpoints=(source, same, target, small)), settings,
                         config=RuntimeConfig(runtime_root=tmp_path), endpoint_invoker=invoker)
    assert runtime.supports_native_switch_advice("b")
    initial_selection = settings.active, dict(settings.think)
    def fail(*args, **kwargs):
        pytest.fail("native switch advice read Python L or attempted provider I/O")
    def message(identity, text, kind=""):
        return LLMMessageIR(MessageRole.USER, (TextPartIR(text),), message_id=identity, semantic_kind=kind)
    ordinary = L1TurnIR("ordinary", (message("u", "hello"),), L1TurnState.SETTLED)
    opaque = L1TurnIR("opaque", (message("u2", "question"), reasoning_message()), L1TurnState.SETTLED)
    unbound = L1TurnIR("unbound", (LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("retained reasoning"),),
        message_id="unbound-a"),), L1TurnState.SETTLED)
    continuity_only = L1TurnIR("continuity", (message("continuity", "summary", "conversation_continuity"),), L1TurnState.SETTLED)
    seed = L1TurnIR("seed", (LLMMessageIR(MessageRole.ASSISTANT, message_id="summary", semantic_kind="runtime_context_summary",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, source.endpoint_id, source.model_id, {
            "_pal_compaction": {"version": 1, "origin": native_origin(source), "input_token_upper_bound": 600},
            "output": [{"type": "compaction", "encrypted_content": "retained-window"}],
        })),), L1TurnState.SETTLED)
    effort = L1TurnIR("effort", (replace(message("effort-u", "update"), metadata={"pal_effort_update": {
        "endpoint_id": source.endpoint_id, "model_id": source.model_id, "wire_shape": source.wire_shape,
        "route_origin": native_origin(source), "effort": "high"}}),), L1TurnState.SETTLED)
    scoped = L1TurnIR("scoped", (LLMMessageIR(MessageRole.DEVELOPER,
        (TextPartIR("Use the user's requested format."),), message_id="scope",
        instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE), message("scoped-u", "hello")), L1TurnState.SETTLED)
    cases = ((), (ordinary,), (opaque,), (unbound,), (continuity_only,), (seed, ordinary), (effort,))
    if getattr(native_module, "HISTORY_CONTROL_PROJECTION_ENABLED", False):
        cases += ((scoped,),)
        text_seed = L1TurnIR("text-seed", (LLMMessageIR(MessageRole.ASSISTANT,
            (TextPartIR("old conversation context"),), message_id="text-summary",
            semantic_kind="runtime_context_summary"),), L1TurnState.SETTLED,
            metadata={"continuity_anchor": "second-u"})
        second = L1TurnIR("second", (message("second-u", "second question"),), L1TurnState.SETTLED)
        cases += ((text_seed, ordinary, second),)
    try:
        for history in cases:
            store = L1TurnStore(history, table_factory=native_turn_table_factory(native_module))
            memory = MemoryService(l1_store=InMemoryL1Store(store))
            core = build_core()
            register_memory(core.context, memory)
            control = LLMControl(core.context, runtime, lambda: "idle")
            try:
                # Actual control host and compiler, including the native pack.
                for destination in (source, same, target):
                    oracle = control._model_switch_prompt(destination, "low")
                    expected = runtime.model_switch_advice(destination.endpoint_id, oracle)
                    with monkeypatch.context() as m:
                        m.setattr(NativeTurnTable, "get", fail)
                        m.setattr(NativeSelectedTurn, "materialize", fail)
                        if store.supports_native_control_projection:
                            m.setattr(MemoryService, "standalone_request_seed", fail)
                            m.setattr(NativeTurnTable, "summary_presentation", fail)
                        m.setattr(runtime, "_count_native_program", fail)
                        m.setattr(runtime, "_count_payload", fail)
                        native = control._model_switch_prompt(destination, "low", runtime)
                        assert isinstance(native, NativeSwitchPrompt)
                        m.setattr(type(native), "compatibility_request", fail)
                        actual = runtime.model_switch_advice(destination.endpoint_id, native)
                        assert actual == expected
                        assert control._model_switch_advice(runtime, destination.endpoint_id, "low") == expected
                    # The exact captured reader remains the legacy view for
                    # explicit extension use; local fixed IDs may differ.
                    assert native.history.read_left() == tuple(m for m in oracle.messages if m.prompt_region == PromptRegionIR.SETTLED_HISTORY)
                assert (settings.active, settings.think) == initial_selection
            finally:
                core.close()
        # A smaller same-model target can require compaction strictly for
        # capacity. Fixed-only overflow must still raise rather than promise
        # that Compaction can solve the problem.
        long_turn = L1TurnIR("long", (message("long-u", "word " * 20_000),), L1TurnState.SETTLED)
        store = L1TurnStore((long_turn,), table_factory=native_turn_table_factory(native_module))
        memory = MemoryService(l1_store=InMemoryL1Store(store))
        history = memory.native_control_history()
        fixed = LLMRequestIR((LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("fixed"),), message_id="fixed"),),
                            (), GenerationPolicyIR(max_output_tokens=100))
        capture = NativeSwitchPrompt(fixed, history)
        expected = runtime.model_switch_advice("small", capture.compatibility_request())
        assert expected.compact_required
        measurements = []
        assessments = []
        assess = host.assess_switch_advice
        measure = host.measure_budget
        def measured(endpoint_id, scope, boundary, request, **kwargs):
            receipt = measure(endpoint_id, scope, boundary, request, **kwargs)
            measurements.append((scope, boundary, receipt.prepared_stable))
            return receipt
        def assessed(*args, **kwargs):
            result = assess(*args, **kwargs)
            assessments.append(result)
            return result
        with monkeypatch.context() as m:
            m.setattr(type(capture), "compatibility_request", fail)
            m.setattr(host, "measure_budget", measured)
            m.setattr(host, "assess_switch_advice", assessed)
            assert runtime.model_switch_advice("small", capture) == expected
            assert runtime.model_switch_advice("small", capture) == expected
            assert len(measurements) == len(assessments) == 2
            history_scope = measurements[0][0]
            assert history_scope and all(row[0] == history_scope and not row[1] for row in measurements)
            assert measurements[0][2] > 0 and measurements[1][2] == 0
            assert all(result.history_prepared == 0 for result in assessments)
            huge = replace(fixed, messages=(replace(fixed.messages[0], parts=(TextPartIR("word " * 20_000),)),))
            with pytest.raises(ValueError, match="fixed prompt"):
                runtime.model_switch_advice("small", replace(capture, fixed=huge))
        # Arbitrary Python message hooks are an explicit compatibility owner,
        # not an excuse to bypass original opaque-replay checks.
        runtime.model_hooks = ModelHookRegistry({target.model_id: ModelHook(target.model_id, adjust_messages=lambda messages: list(messages))})
        runtime.model_adapters = runtime._bind_model_adapters(runtime.endpoint_resolver.endpoints, runtime.model_hooks, runtime.provider_response_hooks)
        assert not runtime.supports_native_switch_advice("b")
        assert runtime.model_switch_advice("b", capture) == runtime.model_switch_advice("b", capture.compatibility_request())
    finally:
        runtime.close()


@pytest.mark.parametrize("catalogue", [False, True])
def test_strict_native_switch_refusal_is_compaction_advice_not_generate_admission(native_module, tmp_path, monkeypatch, catalogue):
    import pytest
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import ThinkingLevel
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.request_contracts import NativeSwitchPrompt
    from pal.llm.transport import DirectEndpointTransport
    from pal.memory.native_turn_storage import native_turn_table_factory, NativeTurnTable
    from pal.memory.native_selection import NativeSelectedTurn
    from pal.memory.turn_ir import L1TurnStore, L1TurnIR, L1TurnState
    from pal.memory.service import InMemoryL1Store, MemoryService

    if not getattr(native_module, "HISTORY_CONTROL_SELECTION_ENABLED", False) or not getattr(native_module, "MODEL_BUDGET_POLICY_ENABLED", False):
        pytest.skip("native control selection and model budget required")
    source, target = endpoint(), endpoint("b", "gpt-6-astra")
    other_service = endpoint("other", credential_ref="OTHER_TEST_KEY")
    from tests.declared_endpoint_policy import migrated
    for spec in (source, target, other_service):
        spec.capabilities_blob = migrated(spec.model_id, spec.wire_shape, spec.base_url, spec.capabilities_blob,
                                          window=spec.context_window)
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    monkeypatch.setenv("SHARED_TEST_KEY", "synthetic-offline")
    def fail(*args, **kwargs):
        pytest.fail("switch advice materialized native L or attempted provider I/O")
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=fail),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    endpoints = (source, target, other_service)
    if catalogue:
        from pal.llm.native_settings import NativeRuntimeSettingsRepository
        from tests.test_native_model_settings import prepare_database
        settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
        settings.set_active_llm_endpoint_id("a")
    else:
        settings = Settings()
    runtime = LLMRuntime(EndpointResolver(endpoints=endpoints), settings,
                         config=RuntimeConfig(runtime_root=tmp_path), endpoint_invoker=invoker)
    def selection():
        return settings.get_active_llm_endpoint_id(), tuple(settings.get_think_level(ep.endpoint_id) for ep in endpoints)
    initial_selection = selection()
    fixed = LLMRequestIR((LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("fixed"),), message_id="fixed"),),
                         (), GenerationPolicyIR(max_output_tokens=100, thinking_level=ThinkingLevel.LOW))
    opaque = reasoning_message()
    ordinary_replay = replace(opaque, replay=replace(opaque.replay, payload={
        "output": [{"id": "m1", "type": "message", "role": "assistant",
                    "content": [{"type": "output_text", "text": "answer"}]}],
    }))
    def capture(messages):
        turns = (L1TurnIR("L", messages, L1TurnState.SETTLED),) if messages else ()
        memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(turns, table_factory=native_turn_table_factory(native_module))))
        return NativeSwitchPrompt(fixed, memory.native_control_history())
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="u")
    continuity = replace(user, semantic_kind="conversation_continuity")
    from pal.llm.ir import ReasoningPartIR
    unbound = replace(opaque, parts=(ReasoningPartIR("retained reasoning"), TextPartIR("answer")), replay=None)
    try:
        assert runtime.supports_native_switch_advice("b")
        if catalogue:
            # Compare the compound command to the exact former two-call
            # catalogue contract, not just its compact/no-compact flag.
            for destination, messages in ((target, ()), (target, (continuity,)), (target, (user, opaque)),
                                           (source, (user, opaque)), (other_service, (user, ordinary_replay)),
                                           (source, (user, unbound))):
                prompt = capture(messages)
                request = prompt.budget_request()
                prepared = runtime._compile_request(destination, request, check_replay=False, switch_advice_host=host)
                guard = replace(prepared.native_replay_guard, check_route=True, check_payload=False, catalogue_history=True)
                base = replace(prepared.request, messages=prompt.fixed.messages, native_history_projection=None)
                previous = host.assess_switch_advice(destination.endpoint_id, prepared.request, base, guard=guard,
                    source_model=source.model_id, target_model=destination.model_id, handoff=prompt.history.handoff,
                    incompatible=prompt.history.unbound_opaque or prepared.switch_history_incompatible,
                    budget_compact=prepared.compact_required, target_budget=prepared.target_input_budget,
                    reserved_output=prepared.request.policy.max_output_tokens)
                actual = runtime.model_switch_advice(destination.endpoint_id, prompt)
                assert (actual.compact_required, actual.target_input_budget, actual.reserved_output_tokens) == (
                    previous.compact_required, previous.history_budget, previous.reserved_output)
                # Explicit materialized input is a separate read-only view;
                # it must not execute the former Python replay scan.
                materialized = prompt.compatibility_request()
                from pal.llm import replay_acceptance, effort_updates
                with monkeypatch.context() as scoped:
                    scoped.setattr(runtime, "_compile_request", fail)
                    scoped.setattr(replay_acceptance, "has_opaque_continuation", fail)
                    scoped.setattr(effort_updates, "incompatible_effort_update", fail)
                    assert runtime.model_switch_advice(destination.endpoint_id, materialized) == actual
            with pytest.raises(LLMRequestPreparationError, match="captured control history"):
                runtime.model_switch_advice("b", capture((user,)).budget_request())
            portable = LLMRuntime(EndpointResolver(endpoints=endpoints), Settings(),
                config=RuntimeConfig(runtime_root=tmp_path),
                endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=fail)))
            try:
                for destination, messages in ((target, ()), (target, (continuity,)), (target, (user, opaque)),
                                               (source, (user, unbound)),
                                               (other_service, (user, ordinary_replay))):
                    materialized = capture(messages).compatibility_request()
                    actual = runtime.model_switch_advice(destination.endpoint_id, materialized)
                    expected = portable.model_switch_advice(destination.endpoint_id, materialized)
                    if destination is other_service:
                        # The strict native path already deliberately refuses
                        # ordinary replay across different access identities.
                        # The legacy oracle misses it; do not weaken admission.
                        assert actual.compact_required and not expected.compact_required
                        assert (actual.target_input_budget, actual.reserved_output_tokens) == (
                            expected.target_input_budget, expected.reserved_output_tokens)
                    else:
                        assert actual == expected
            finally:
                portable.close()
            assert selection() == initial_selection
        from pal.llm.native_model_invocation import NativeRouteAdmission
        def fence(*args, **kwargs):
            pytest.fail("strict switch advice entered Python compatibility route admission")
        monkeypatch.setattr(NativeRouteAdmission, "select", staticmethod(fence))
        if catalogue:
            monkeypatch.setattr(ShapeEndpointInvoker, "native_history_admission", fence)
            monkeypatch.setattr(host, "prepare_catalog_replay_guard", fence)
            monkeypatch.setattr(host, "compile_catalog_admission", fence)
            monkeypatch.setattr(host, "measure_budget", fence)
        monkeypatch.setattr(invoker.transport, "frames", fail)
        monkeypatch.setattr(runtime, "_count_native_program", fail)
        monkeypatch.setattr(runtime, "_count_payload", fail)
        monkeypatch.setattr(NativeTurnTable, "get", fail)
        monkeypatch.setattr(NativeSelectedTurn, "materialize", fail)
        monkeypatch.setattr(NativeSwitchPrompt, "compatibility_request", fail)
        with monkeypatch.context() as scoped:
            if catalogue:
                scoped.setattr(host, "prepare_catalogue_request", fence)
                scoped.setattr(host, "assess_switch_advice", fence)
                scoped.setattr(runtime, "_compile_request", fence)
            assert not runtime.model_switch_advice("b", capture(())).compact_required
            assert not runtime.model_switch_advice("b", capture((continuity,))).compact_required
            if catalogue:
                huge = replace(fixed, messages=(replace(fixed.messages[0], parts=(TextPartIR("word " * 150_000),)),))
                with pytest.raises(ValueError, match="fixed prompt"):
                    runtime.model_switch_advice("b", replace(capture(()), fixed=huge))
                generation = runtime.cache_profile_generation
                runtime.cache_profile_generation += 1
                try:
                    with pytest.raises(LLMEndpointSpecStaleError):
                        runtime.model_switch_advice("b", capture(()))
                finally:
                    runtime.cache_profile_generation = generation
        for message in (opaque, ordinary_replay):
            prompt = capture((user, message))
            assert not runtime.model_switch_advice("a", prompt).compact_required
            advice = runtime.model_switch_advice("b", prompt)
            assert advice.compact_required
            assert advice.target_input_budget > 0
            with pytest.raises(LLMRequestPreparationError, match="history_features"):
                runtime._compile_request(target, prompt.budget_request())
            # A generic compile without replay validation is NOT switch advice.
            with pytest.raises(LLMRequestPreparationError, match="history_features"):
                runtime._compile_request(target, prompt.budget_request(), check_replay=False)
        # No cross-model handoff and no opaque reasoning: admission alone
        # requires Compact when the same model has a different access identity.
        assert runtime.model_switch_advice("other", capture((user, ordinary_replay))).compact_required
        annotated_fixed = replace(fixed, messages=(replace(fixed.messages[0], metadata={"new_owner_field": True}),))
        assert runtime.model_switch_advice("b", replace(capture((user, opaque)), fixed=annotated_fixed)).compact_required
        invalid_fixed = replace(fixed, messages=(replace(fixed.messages[0], metadata={"preserve_replay_for_output_recovery": True}),))
        with pytest.raises(LLMRequestPreparationError, match="history_features"):
            runtime.model_switch_advice("b", replace(capture((user, opaque)), fixed=invalid_fixed))
        assert selection() == initial_selection
    finally:
        runtime.close()


def test_native_control_selection_preserves_scoped_and_refuses_active_history(native_module):
    import pytest
    from pal.llm.ir import InstructionScopeIR
    from pal.memory.native_turn_storage import native_turn_table_factory, TableCode
    from pal.memory.turn_ir import L1TurnStore, L1TurnIR, L1TurnState
    from pal.memory.service import MemoryService, InMemoryL1Store

    if not getattr(native_module, "HISTORY_CONTROL_SELECTION_ENABLED", False):
        pytest.skip("native control selection required")
    store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    base = L1TurnIR("L", (LLMMessageIR(MessageRole.USER, (TextPartIR("fixed"),), message_id="u"),), L1TurnState.SETTLED)
    store.append(base)
    selection = memory.native_control_history()
    assert selection is not None and selection.handoff and not selection.unbound_opaque
    store.select_native_history("")
    token = store._records._selected_cache[1]
    preserved_token = store._records._selected_scoped_cache[1] if store.supports_native_control_projection else None
    store.begin("R", user_text="active")
    # Normal settled read legitimately retains its warm token while R changes;
    # control may not omit an active record that the legacy capture includes.
    assert store._records._native.control_selection(token)[0] == TableCode.UNSUPPORTED
    if preserved_token is not None:
        assert store._records._native.control_projection(preserved_token, 0, 0)[0] == TableCode.UNSUPPORTED
    assert memory.native_control_history() is None
    store.replace_all((base,))
    assert memory.native_control_history() is not None
    scoped = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("scoped"),), message_id="scope",
                          instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE)
    store.replace(replace(base, revision=1, messages=(scoped, *base.messages)))
    preserved = memory.native_control_history()
    if store.supports_native_control_projection:
        assert preserved is not None
        assert preserved.batches[0].message_ids == ("scope", "u")
        assert tuple(m.message_id for m in preserved.read_left()) == ("scope", "u")
    else:
        assert preserved is None
    assert store.select_native_history("").batches[0].message_ids == ("u",)
    assert selection.read_left()[0].text == "fixed"


def test_strict_native_selection_commit_uses_cold_model_access(native_module, tmp_path, monkeypatch):
    import pytest
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.transport import DirectEndpointTransport

    def forbidden(*args, **kwargs):
        raise AssertionError("selection must not mount a generation or access provider credentials")

    source = endpoint()
    targets = tuple(endpoint(name, f"fixture-{name}", provider=provider, wire_shape=shape,
                             base_url="https://example.invalid/v1", supports_vision=False)
                    for name, provider, shape in (("response", "openai", "openai_response"),
                        ("completion", "deepseek", "openai_completion"),
                        ("messages", "anthropic", "anthropic_messages"),
                        ("interactions", "google", "gemini_interactions")))
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    settings = Settings()
    runtime = LLMRuntime(EndpointResolver(endpoints=(source, *targets)), settings,
        config=RuntimeConfig(runtime_root=tmp_path), endpoint_invoker=invoker)
    try:
        monkeypatch.setattr(host, "mount", forbidden)
        assert not hasattr(host, "resume_access")
        monkeypatch.setattr(invoker.transport, "frames", forbidden)
        for target in targets:
            runtime.apply_model_selection(target.endpoint_id, "low")
            assert settings.active == runtime.active_endpoint_id == target.endpoint_id
            runtime.resume_subscription(target.endpoint_id)
            if target.endpoint_id == "completion":
                from pal.llm.cache_policy import CacheProfileError
                request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("fixture"),)),), (), GenerationPolicyIR(128))
                with pytest.raises(CacheProfileError, match="native provider hook has no image"):
                    runtime._compile_request(target, request, count_native=False)
    finally:
        runtime.close()


def test_native_model_selection_partial_receipts_preserve_durable_truth(native_module, tmp_path, monkeypatch):
    import pytest
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.transport import DirectEndpointTransport

    source, target = endpoint(), endpoint("b", "gpt-6.2-sol")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "no-network"),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    settings = Settings()
    runtime = LLMRuntime(EndpointResolver(endpoints=(source, target)), settings,
                         config=RuntimeConfig(runtime_root=tmp_path), endpoint_invoker=invoker)
    order = []
    def access(value):
        assert value.endpoint_id == "b"
        assert settings.active == runtime.active_endpoint_id == "a"
        order.append("access")
        return "rearmed"
    def retire(value):
        assert value == "b"
        assert settings.active == runtime.active_endpoint_id == "a"
        order.append("retire")
    try:
        monkeypatch.setattr(invoker, "user_selected", access)
        monkeypatch.setattr(invoker, "activate_endpoint", retire)
        original = settings.set_active_llm_endpoint_id
        def fail(value):
            order.append("store")
            original(value)
            raise RuntimeError("fixture durable write failed")
        with monkeypatch.context() as patch:
            patch.setattr(settings, "set_active_llm_endpoint_id", fail)
            with pytest.raises(RuntimeError, match=r"access rearmed=True; transport retired=True; settings committed=False"):
                runtime.apply_model_selection("b", "high")
        assert order == ["access", "retire", "store"]
        assert settings.active == runtime.active_endpoint_id == "a"
        assert settings.get_think_level("b") is None
        runtime.apply_model_selection("b", "high")
        assert settings.active == runtime.active_endpoint_id == "b"
        assert settings.get_think_level("b") == runtime.think_level == "high"
    finally:
        runtime.close()


def test_native_control_continuity_is_a_detached_exact_seed(native_module, monkeypatch):
    from pal.memory.native_turn_storage import native_turn_table_factory, NativeTurnTable, TableCode
    from pal.memory.turn_ir import L1TurnStore, L1TurnIR, L1TurnState
    from pal.memory.service import MemoryService, InMemoryL1Store
    from pal.memory.native_selection import NativeSelectedTurn

    if not getattr(native_module, "HISTORY_CONTROL_SELECTION_ENABLED", False):
        pytest.skip("native control selection required")
    summary = L1TurnIR("summary", (LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("old summary"),),
        semantic_kind="runtime_context_summary", message_id="summary-source"),), L1TurnState.SETTLED)
    ordinary = L1TurnIR("ordinary", (LLMMessageIR(MessageRole.USER, (TextPartIR("current user"),),
        message_id="user-message"),), L1TurnState.SETTLED)
    store = L1TurnStore((summary, ordinary), table_factory=native_turn_table_factory(native_module))
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    if not getattr(native_module, "HISTORY_CONTROL_PROJECTION_ENABLED", False):
        pytest.skip("preserved native control projection required")
    assert store.supports_native_control_projection
    from pal.memory.turn_storage import L1TurnProtocolError
    with monkeypatch.context() as missing:
        missing.setattr(native_module, "read_control_seed", None)
        with pytest.raises(L1TurnProtocolError, match="advertised native control projection"):
            L1TurnStore(table_factory=native_turn_table_factory(native_module))
    # A read-only query may resolve the virtual anchor but cannot
    # manufacture the frozen placement, write anchor metadata or attach a root.
    assert memory.history_owner_state_if_attached() is None
    identity = store._records.summary_identity()
    anchored = memory.native_control_history()
    assert anchored is not None
    assert anchored.read_left()[0].message_id == "user-message"
    assert anchored.read_left()[0].metadata["continuity_id"] == "summary-source"
    assert anchored.read_left()[0].text.endswith("current user")
    assert store._records.summary_identity() == identity
    assert memory.history_owner_state_if_attached() is None
    assert "continuity_anchor" not in store.get("summary").metadata
    assert memory.native_control_history() is anchored
    memory.history_root.promote()
    expected = store.continuity.standalone_message()

    def fail(*args, **kwargs):
        pytest.fail("native control seed materialized Python history")

    with monkeypatch.context() as m:
        m.setattr(NativeTurnTable, "summary_presentation", fail)
        m.setattr(NativeTurnTable, "get", fail)
        m.setattr(NativeSelectedTurn, "materialize", fail)
        m.setattr(MemoryService, "standalone_request_seed", fail)
        history = memory.native_control_history()
        assert history is not None and history.batches[0].message_ids == (expected.message_id,)
        again = memory.native_control_history()
        assert again is not None and again.series is history.series
        assert again.batches[0].record_token == history.batches[0].record_token
    assert history.read_left()[0] == expected
    # An actual table replacement cannot revoke the immutable cold reader.
    store.replace_all((ordinary,))
    assert history.read_left()[0] == expected
    assert memory.native_control_history().read_left()[0].message_id == "user-message"

    duplicate = replace(ordinary, messages=(LLMMessageIR(MessageRole.USER, (TextPartIR("duplicate"),),
        message_id=expected.message_id),))
    store.replace_all((summary, duplicate))
    memory.history_root.promote()
    assert memory.native_control_history() is None


@pytest.mark.parametrize("anchor", ["", "no-longer-visible"])
def test_native_control_inserts_detached_seed_after_leading_instructions(native_module, anchor):
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnStore, L1TurnIR, L1TurnState
    from pal.memory.service import MemoryService, InMemoryL1Store

    if not getattr(native_module, "HISTORY_CONTROL_PROJECTION_ENABLED", False):
        pytest.skip("preserved native control projection required")
    seed = L1TurnIR("summary", (LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("old context"),),
        message_id="summary-source", semantic_kind="runtime_context_summary"),), L1TurnState.SETTLED,
        metadata={"continuity_anchor": anchor} if anchor else {})
    headers = L1TurnIR("headers", (LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("leading"),),
        message_id="header"), LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("old answer"),),
        message_id="old-answer")), L1TurnState.SETTLED)
    store = L1TurnStore((seed, headers), table_factory=native_turn_table_factory(native_module))
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    before = store._records.summary_identity()
    history = memory.native_control_history()
    assert history is not None and history.series is not None
    assert history.series.message_count == 3
    assert tuple(message.message_id for message in history.read_left()) == (
        "header", "continuity:summary-source", "old-answer")
    assert tuple(identity for batch in history.batches for identity in batch.message_ids) == (
        "header", "continuity:summary-source", "old-answer")
    assert history.read_left()[1] == store.continuity.standalone_message()
    assert store._records.summary_identity() == before
    assert store.get("summary").metadata == seed.metadata
    assert memory.history_owner_state_if_attached() is None
