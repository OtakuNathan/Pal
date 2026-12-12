"""Tests for the interactive setup wizard.

Covers:
- multiline_input helper
- seed_from_wizard integration (identity, endpoints, channel, secrets, settings)
- re-run / upsert on existing database
- systemd / launchd service generation and conflict avoidance
"""

from __future__ import annotations

from pal.shared.tool_protocol import new_tool_call

import os
import shutil
import sqlite3
import tempfile
import unittest
from io import StringIO
from pathlib import Path
from unittest.mock import patch

from pal.wizard import WizardService
from pal.wizard.prompts import (
    WizardChannel,
    WizardCollectedData,
    WizardIdentity,
    WizardLLMEndpoint,
    WizardMemoryEmbedding,
    multiline_input,
    normalize_telegram_binding_key,
    run_llm_endpoint_preflight,
)


def _make_collected() -> WizardCollectedData:
    return WizardCollectedData(
        identity=WizardIdentity(
            display_name="TestPal",
            language="zh",
            vibe="Warm and concise.",
            tone="Direct",
            core_policy=["Never fabricate memory."],
            timezone="Asia/Shanghai",
        ),
        endpoints=[
            WizardLLMEndpoint(
                endpoint_id="anthropic-claude-sonnet-4-20250514",
                model_id="claude-sonnet-4-20250514", provider="anthropic",
                wire_shape="anthropic_messages",
                base_url="https://api.anthropic.com/v1/messages",
                api_key="sk-test-key-123",
                context_window=200000,
                max_output_tokens=16384,
                thinking_levels=["off", "low", "medium", "high"],
                default_thinking_level="medium",
                supports_tools=True,
                supports_streaming=True,
                supports_vision=True,
                priority=0,
            ),
        ],
        channel=WizardChannel(
            endpoint_id="socket_default",
            channel_kind="socket",
            binding_key="/tmp/test-pal-wizard/pal.sock",
        ),
        active_endpoint_id="anthropic-claude-sonnet-4-20250514",
    )


class TestMultilineInput(unittest.TestCase):
    @patch("builtins.input")
    def test_single_line_then_sentinel(self, mock_input: object) -> None:
        mock_input.side_effect = ["hello world", "."]
        result = multiline_input("Test")
        self.assertEqual(result, "hello world")

    @patch("builtins.input")
    def test_multiple_lines(self, mock_input: object) -> None:
        mock_input.side_effect = ["line 1", "line 2", "line 3", "."]
        result = multiline_input("Test")
        self.assertEqual(result, "line 1\nline 2\nline 3")

    @patch("builtins.input")
    def test_empty_input(self, mock_input: object) -> None:
        mock_input.side_effect = ["."]
        result = multiline_input("Test")
        self.assertEqual(result, "")

    @patch("builtins.input")
    def test_eof_terminates(self, mock_input: object) -> None:
        mock_input.side_effect = EOFError
        result = multiline_input("Test")
        self.assertEqual(result, "")


class TestTelegramWizardInput(unittest.TestCase):
    def test_numeric_user_binding_is_normalized(self) -> None:
        self.assertEqual(normalize_telegram_binding_key("8620024896"), "user:8620024896")

    def test_negative_numeric_chat_binding_is_normalized(self) -> None:
        self.assertEqual(normalize_telegram_binding_key("-10012345"), "chat:-10012345")

    def test_scoped_binding_is_preserved(self) -> None:
        self.assertEqual(normalize_telegram_binding_key("chat:12345"), "chat:12345")


class TestSeedFromWizard(unittest.TestCase):
    def setUp(self) -> None:
        self.runtime_root = Path(tempfile.mkdtemp(prefix="pal_wizard_test_"))
        self.wizard = WizardService()
        self.registration = self.wizard.provision_runtime(
            display_name="Wizard Test",
            runtime_root=self.runtime_root,
            db_filename="pal_test.sqlite3",
            pal_entrypoint="pal.runtime.test",
        )
        self.database = self.wizard.create_database(self.registration)

    def tearDown(self) -> None:
        self.database.close()
        shutil.rmtree(self.runtime_root, ignore_errors=True)

    def test_invalid_thinking_declaration_precedes_all_setup_writes(self) -> None:
        from pal.llm.endpoint_spec import LLMEndpointSpecError

        collected = _make_collected()
        collected.endpoints[0].thinking_levels = ["minimal", "high"]
        collected.endpoints[0].default_thinking_level = "minimal"
        with patch("pal.identity.IdentityRepository.ensure_defaults") as identity:
            with patch("pal.llm.secret_store.EncryptedFileSecretStore.set_secret") as secret:
                with self.assertRaises(LLMEndpointSpecError):
                    self.wizard.seed_from_wizard(self.registration, collected)
                identity.assert_not_called()
                secret.assert_not_called()

    def test_seed_from_wizard_writes_identity(self) -> None:
        from pal.identity import IdentityRepository

        collected = _make_collected()
        self.wizard.seed_from_wizard(self.registration, collected)

        repo = IdentityRepository()
        persona = repo.get_persona()
        self.assertIsNotNone(persona)
        self.assertEqual(persona.display_name, "TestPal")
        self.assertEqual(persona.language, "zh")
        self.assertEqual(persona.vibe, "Warm and concise.")

    def test_seed_from_wizard_writes_llm_endpoint(self) -> None:
        from pal.llm import LLMEndpointRepository

        collected = _make_collected()
        self.wizard.seed_from_wizard(self.registration, collected)

        repo = LLMEndpointRepository()
        endpoints = repo.list_enabled()
        self.assertEqual(len(endpoints), 1)
        self.assertEqual(endpoints[0].endpoint_id, "anthropic-claude-sonnet-4-20250514")
        self.assertEqual(endpoints[0].model_id, "claude-sonnet-4-20250514")
        self.assertEqual(endpoints[0].wire_shape, "anthropic_messages")
        self.assertEqual(endpoints[0].context_window, 200000)

    def test_seed_from_wizard_stores_api_key(self) -> None:
        from pal.llm import LLMEndpointRepository, LLMCredentialResolver
        from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef

        collected = _make_collected()
        self.wizard.seed_from_wizard(self.registration, collected)

        secrets_path = self.runtime_root / "secrets.json"
        store = EncryptedFileSecretStore(str(secrets_path))
        key = store.get_secret(SecretRef(service="anthropic-claude-sonnet-4-20250514", account="api-key"))
        self.assertEqual(key, "sk-test-key-123")
        endpoint = LLMEndpointRepository().list_enabled()[0]
        self.assertIsNotNone(endpoint)
        self.assertEqual(LLMCredentialResolver(secret_store=store).resolve_api_key(endpoint), "sk-test-key-123")

    def test_websocket_transport_survives_wizard_save_and_reload(self) -> None:
        from pal.llm import LLMEndpointRepository

        collected = _make_collected()
        collected.endpoints[0].wire_shape = "openai_response"
        collected.endpoints[0].transport = "websocket"
        self.wizard.seed_from_wizard(self.registration, collected)
        self.assertEqual(LLMEndpointRepository().list_enabled()[0].transport, "websocket")
        reloaded = self.wizard.load_existing_wizard_data(self.runtime_root)
        self.assertIsNotNone(reloaded)
        self.assertEqual(reloaded.endpoints[0].transport, "websocket")

    def test_load_existing_wizard_data_reads_current_runtime(self) -> None:
        collected = _make_collected()
        self.wizard.seed_from_wizard(self.registration, collected)

        existing = self.wizard.load_existing_wizard_data(self.runtime_root)

        self.assertIsNotNone(existing)
        assert existing is not None
        self.assertEqual(existing.identity.display_name, "TestPal")
        self.assertEqual(existing.identity.language, "zh")
        self.assertEqual(existing.identity.timezone, "Asia/Shanghai")
        self.assertEqual(existing.endpoints[0].endpoint_id, "anthropic-claude-sonnet-4-20250514")
        self.assertIsNone(existing.endpoints[0].api_key)
        self.assertEqual(existing.active_endpoint_id, "anthropic-claude-sonnet-4-20250514")
        self.assertEqual(existing.channel.endpoint_id, "socket_default")
        self.assertEqual(existing.channel.binding_key, "/tmp/test-pal-wizard/pal.sock")

    def test_seed_from_wizard_writes_memory_embedding_remote_config(self) -> None:
        from pal.core.runtime_config import RuntimeConfig

        collected = _make_collected()
        collected.memory_embedding = WizardMemoryEmbedding(
            remote_ollama_base_urls=["192.168.31.145:11434", "http://mac.local:11434/"],
            model_name="bge-m3",
        )

        self.wizard.seed_from_wizard(self.registration, collected)

        config_text = (self.runtime_root / "config.toml").read_text(encoding="utf-8")
        cfg = RuntimeConfig.load(self.runtime_root)
        self.assertIn("[memory]", config_text)
        self.assertEqual(
            cfg.embedding_ollama_remote_base_urls,
            ("http://192.168.31.145:11434", "http://mac.local:11434"),
        )

        existing = self.wizard.load_existing_wizard_data(self.runtime_root)
        self.assertIsNotNone(existing)
        assert existing is not None
        self.assertEqual(
            existing.memory_embedding.remote_ollama_base_urls,
            ["http://192.168.31.145:11434", "http://mac.local:11434"],
        )

    def test_seed_from_wizard_can_remove_memory_embedding_remote_config(self) -> None:
        from pal.core.runtime_config import RuntimeConfig

        (self.runtime_root / "config.toml").write_text(
            '[read]\nmax_lines_to_read = 123\n\n[memory]\nkeep_recent_tool_messages = 9\nembedding_ollama_remote_base_urls = ["http://old:11434"]\n',
            encoding="utf-8",
        )
        collected = _make_collected()
        collected.memory_embedding = WizardMemoryEmbedding(remote_ollama_base_urls=[], model_name="bge-m3")

        self.wizard.seed_from_wizard(self.registration, collected)

        config_text = (self.runtime_root / "config.toml").read_text(encoding="utf-8")
        cfg = RuntimeConfig.load(self.runtime_root)
        self.assertEqual(cfg.max_lines_to_read, 123)
        self.assertNotIn("keep_recent_tool_messages", config_text)
        self.assertEqual(cfg.embedding_ollama_remote_base_urls, ())
        self.assertNotIn("http://old:11434", config_text)

    def test_seed_from_wizard_sets_active_endpoint(self) -> None:
        from pal.llm import RuntimeSettingRepository

        collected = _make_collected()
        self.wizard.seed_from_wizard(self.registration, collected)

        settings = RuntimeSettingRepository()
        active = settings.get_active_llm_endpoint_id()
        self.assertEqual(active, "anthropic-claude-sonnet-4-20250514")

    def test_seed_from_wizard_writes_channel(self) -> None:
        from pal.channel import ChannelEndpointRepository

        collected = _make_collected()
        self.wizard.seed_from_wizard(self.registration, collected)

        repo = ChannelEndpointRepository()
        ep = repo.get("socket_default")
        self.assertIsNotNone(ep)
        self.assertEqual(ep.channel_kind, "socket")

    def test_seed_from_wizard_writes_telegram_channel(self) -> None:
        from pal.channel import ChannelEndpointRepository

        collected = _make_collected()
        collected.channel = WizardChannel(
            endpoint_id="telegram_main",
            channel_kind="telegram",
            binding_key="chat:12345",
            binding_metadata={"bot_token": "123456:ABC"},
            supports_typing=True,
            supports_receipt_marker=True,
        )
        self.wizard.seed_from_wizard(self.registration, collected)

        repo = ChannelEndpointRepository()
        ep = repo.get("telegram_main")
        self.assertIsNotNone(ep)
        self.assertEqual(ep.channel_kind, "telegram")
        self.assertEqual(ep.binding_metadata.get("bot_token"), "123456:ABC")
        socket = repo.get("socket_default")
        self.assertIsNotNone(socket)
        self.assertEqual(socket.channel_kind, "socket")
        self.assertEqual(socket.binding_key, str(self.runtime_root / "pal.sock"))
        self.assertTrue(socket.enabled)
        self.assertIsNone(socket.detached_at)

    def test_seed_from_wizard_reattaches_recovery_socket_channel(self) -> None:
        from pal.channel import ChannelEndpointRepository

        repo = ChannelEndpointRepository()
        repo.upsert(
            endpoint_id="socket_default",
            channel_kind="socket",
            binding_key=str(self.runtime_root / "pal.sock"),
            enabled=False,
            detached_at="2026-01-01T00:00:00Z",
            supports_typing=False,
            supports_receipt_marker=False,
            binding_metadata={},
            send_policy_blob={},
        )
        collected = _make_collected()
        collected.channel = WizardChannel(
            endpoint_id="telegram_main",
            channel_kind="telegram",
            binding_key="chat:12345",
            binding_metadata={"bot_token": "123456:ABC"},
            supports_typing=True,
            supports_receipt_marker=True,
        )

        self.wizard.seed_from_wizard(self.registration, collected)

        socket = repo.get("socket_default")
        self.assertIsNotNone(socket)
        self.assertTrue(socket.enabled)
        self.assertIsNone(socket.detached_at)

    def test_load_existing_wizard_data_prefers_telegram_over_recovery_socket(self) -> None:
        from pal.channel import ChannelEndpointRepository

        collected = _make_collected()
        collected.channel = WizardChannel(
            endpoint_id="telegram_main",
            channel_kind="telegram",
            binding_key="chat:12345",
            binding_metadata={"bot_token": "123456:ABC"},
            supports_typing=True,
            supports_receipt_marker=True,
        )
        self.wizard.seed_from_wizard(self.registration, collected)
        ChannelEndpointRepository().upsert(
            endpoint_id="null", channel_kind="null", binding_key="/dev/null", enabled=True,
        )

        existing = self.wizard.load_existing_wizard_data(self.runtime_root)

        self.assertIsNotNone(existing)
        assert existing is not None
        self.assertEqual(existing.channel.endpoint_id, "telegram_main")
        self.assertEqual(existing.channel.channel_kind, "telegram")

    def test_load_existing_wizard_data_does_not_choose_sink_over_socket(self) -> None:
        from pal.channel import ChannelEndpointRepository

        self.wizard.seed_from_wizard(self.registration, _make_collected())
        ChannelEndpointRepository().upsert(
            endpoint_id="null", channel_kind="null", binding_key="/dev/null", enabled=True,
        )
        existing = self.wizard.load_existing_wizard_data(self.runtime_root)
        self.assertIsNotNone(existing)
        self.assertEqual(existing.channel.channel_kind, "socket")

    def test_seed_from_wizard_seeds_only_search_provider_state(self) -> None:
        from pal.llm import RuntimeSettingRepository

        collected = _make_collected()
        self.wizard.seed_from_wizard(self.registration, collected)

        settings = RuntimeSettingRepository()
        self.assertEqual(settings.get("active_web_search_provider_id"), "brave_search_default")
        self.assertIsNone(settings.get("active_web_fetch_provider_id"))

    def test_rerun_seed_from_wizard_updates_in_place(self) -> None:
        from pal.identity import IdentityRepository
        from pal.llm import LLMEndpointRepository

        collected = _make_collected()
        self.wizard.seed_from_wizard(self.registration, collected)

        updated = _make_collected()
        updated.identity.display_name = "UpdatedPal"
        updated.endpoints[0] = WizardLLMEndpoint(
            endpoint_id="anthropic-claude-opus-4-20250514",
            model_id="claude-opus-4-20250514", provider="anthropic",
            wire_shape="anthropic_messages",
            base_url="https://api.anthropic.com/v1/messages",
            api_key=None,
            context_window=200000,
            max_output_tokens=16384,
            thinking_levels=["off", "low", "medium", "high"],
            default_thinking_level="medium",
            supports_tools=True,
            supports_streaming=True,
            supports_vision=True,
            priority=0,
        )
        updated.active_endpoint_id = updated.endpoints[0].endpoint_id
        self.wizard.seed_from_wizard(self.registration, updated)

        persona = IdentityRepository().get_persona()
        self.assertEqual(persona.display_name, "UpdatedPal")

        endpoints = LLMEndpointRepository().list_enabled()
        self.assertEqual(len(endpoints), 2)
        self.assertIn("claude-opus-4-20250514", [ep.model_id for ep in endpoints])

    def test_rerun_seed_from_wizard_preserves_existing_api_key_when_blank(self) -> None:
        from pal.llm import LLMEndpointRepository, LLMCredentialResolver
        from pal.llm.secret_store import EncryptedFileSecretStore

        collected = _make_collected()
        self.wizard.seed_from_wizard(self.registration, collected)

        updated = _make_collected()
        updated.endpoints[0].api_key = None
        updated.endpoints[0].notes = "Updated without key"
        self.wizard.seed_from_wizard(self.registration, updated)

        store = EncryptedFileSecretStore(str(self.runtime_root / "secrets.json"))
        endpoint = LLMEndpointRepository().list_enabled()[0]
        self.assertIsNotNone(endpoint)
        self.assertEqual(
            LLMCredentialResolver(secret_store=store).resolve_api_key(endpoint),
            "sk-test-key-123",
        )

    def test_seed_from_wizard_multiple_endpoints(self) -> None:
        from pal.llm import LLMEndpointRepository

        collected = _make_collected()
        collected.endpoints.append(
            WizardLLMEndpoint(
                endpoint_id="deepseek-deepseek-chat",
                model_id="deepseek-chat", provider="deepseek",
                wire_shape="openai_completion",
                base_url="https://api.deepseek.com/v1/chat/completions",
                api_key="ds-test-key",
                context_window=64000,
                max_output_tokens=8192,
                thinking_levels=["off"],
                default_thinking_level="off",
                supports_tools=True,
                supports_streaming=True,
                supports_vision=False,
                priority=1,
            ),
        )
        self.wizard.seed_from_wizard(self.registration, collected)

        endpoints = LLMEndpointRepository().list_enabled()
        self.assertEqual(len(endpoints), 2)
        self.assertEqual(endpoints[0].endpoint_id, "anthropic-claude-sonnet-4-20250514")
        self.assertEqual(endpoints[1].endpoint_id, "deepseek-deepseek-chat")

class TestLLMPreflight(unittest.TestCase):
    def test_preflight_passes_text_and_tool_probe(self) -> None:
        from pal.llm import generation_result_from_values
        from pal.shared.tool_protocol import ToolCallIR

        class FakeInvoker:
            def __init__(self) -> None:
                self.calls = []

            def invoke(self, endpoint, request, *, timeout_seconds=180.0):
                self.calls.append((endpoint, request, timeout_seconds))
                if request.tools:
                    return generation_result_from_values(tool_calls=[new_tool_call(name="pal_preflight_probe", args={"ok": True})]).response, ()
                return generation_result_from_values(text="PAL_PREFLIGHT_OK").response, ()

        invoker = FakeInvoker()
        result = run_llm_endpoint_preflight(_make_collected().endpoints[0], timeout_seconds=7, invoker=invoker)

        self.assertEqual(result.status, "ok")
        self.assertTrue(result.text_ok)
        self.assertTrue(result.tool_ok)
        self.assertEqual(len(invoker.calls), 2)
        self.assertEqual(invoker.calls[0][0].provider, "anthropic")
        self.assertEqual(invoker.calls[0][2], 7)
        self.assertEqual(invoker.calls[1][1].tools[0].name, "pal_preflight_probe")

    def test_preflight_errors_when_text_call_fails(self) -> None:
        class FailingInvoker:
            def invoke(self, endpoint, request, *, timeout_seconds=180.0):
                _ = endpoint, request, timeout_seconds
                raise RuntimeError("bad key")

        result = run_llm_endpoint_preflight(_make_collected().endpoints[0], invoker=FailingInvoker())

        self.assertEqual(result.status, "error")
        self.assertIn("bad key", result.detail)

    def test_preflight_warns_when_tool_probe_returns_text(self) -> None:
        from pal.llm import generation_result_from_values

        class TextOnlyInvoker:
            def invoke(self, endpoint, request, *, timeout_seconds=180.0):
                _ = endpoint, request, timeout_seconds
                return generation_result_from_values(text="PAL_PREFLIGHT_OK").response, ()

        result = run_llm_endpoint_preflight(_make_collected().endpoints[0], invoker=TextOnlyInvoker())

        self.assertEqual(result.status, "warn")
        self.assertTrue(result.text_ok)
        self.assertFalse(result.tool_ok)

class TestServiceGeneration(unittest.TestCase):
    def test_resolve_pal_command_prefers_invoked_console_script(self) -> None:
        from pal.wizard import cli as cli_mod

        tmp = Path(tempfile.mkdtemp(prefix="pal_bin_test_"))
        pal_script = tmp / "pal"
        pal_script.write_text("#!/bin/sh\n", encoding="utf-8")
        try:
            with patch.object(cli_mod.sys, "argv", [str(pal_script), "setup"]):
                with patch.object(cli_mod.shutil, "which", return_value="/usr/local/bin/pal"):
                    self.assertEqual(cli_mod._resolve_pal_command(), [str(pal_script)])
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_generate_service_content_no_debug(self) -> None:
        from pal.wizard.cli import _generate_service_content

        with patch.dict(os.environ):
            # This case tests the default log root, not the enclosing test
            # runner's isolated PAL_LOG_ROOT.
            os.environ.pop("PAL_LOG_ROOT", None)
            content = _generate_service_content(
                pal_bin="/usr/local/bin/pal",
                runtime_root=Path("/home/test/.pal"),
            )
        self.assertIn("ExecStart=/usr/local/bin/pal run --runtime-root /home/test/.pal\n", content)
        self.assertIn("ExecStartPre=/usr/bin/mkdir -p /tmp/pal", content)
        self.assertNotIn("--debug-prompt", content)
        self.assertIn("Restart=on-failure", content)
        self.assertIn("KillMode=mixed", content)
        self.assertIn("StandardOutput=journal", content)
        self.assertIn("StandardError=journal", content)
        self.assertIn('Environment="PAL_SERVICE_LOG_SINK=systemd_journal"', content)
        self.assertIn('Environment="PAL_SERVICE_LOG_TAG=pal"', content)
        self.assertNotIn("append:/tmp/pal/pal.log", content)
        self.assertIn("WantedBy=default.target", content)

    def test_generate_service_content_includes_proxy_environment(self) -> None:
        from pal.wizard.cli import _generate_service_content

        content = _generate_service_content(
            pal_bin="/usr/local/bin/pal",
            runtime_root=Path("/home/test/.pal"),
            environment={"PYTHONUNBUFFERED": "1", "https_proxy": "http://127.0.0.1:8118"},
        )

        self.assertIn('Environment="PYTHONUNBUFFERED=1"', content)
        self.assertIn('Environment="https_proxy=http://127.0.0.1:8118"', content)
        self.assertIn('Environment="PAL_SERVICE_LOG_SINK=systemd_journal"', content)

    def test_runtime_service_environment_carries_proxy_vars(self) -> None:
        from pal.wizard.cli import _runtime_service_environment

        with patch.dict(os.environ, {"https_proxy": "http://127.0.0.1:8118", "NO_PROXY": "localhost"}, clear=True):
            environment = _runtime_service_environment()

        self.assertEqual(environment["PYTHONUNBUFFERED"], "1")
        self.assertEqual(environment["https_proxy"], "http://127.0.0.1:8118")
        self.assertEqual(environment["NO_PROXY"], "localhost")

    def test_pick_service_name_no_conflict(self) -> None:
        from pal.wizard import cli as cli_mod

        tmp = Path(tempfile.mkdtemp(prefix="pal_svc_test_"))
        original = cli_mod._SYSTEMD_USER_DIR
        cli_mod._SYSTEMD_USER_DIR = tmp
        try:
            result = cli_mod._pick_service_name(Path("/home/test/.pal"))
            self.assertEqual(result, "pal.service")
        finally:
            cli_mod._SYSTEMD_USER_DIR = original
            shutil.rmtree(tmp, ignore_errors=True)

    def test_pick_service_name_same_runtime_reuses(self) -> None:
        from pal.wizard import cli as cli_mod

        tmp = Path(tempfile.mkdtemp(prefix="pal_svc_test_"))
        original = cli_mod._SYSTEMD_USER_DIR
        cli_mod._SYSTEMD_USER_DIR = tmp
        try:
            (tmp / "pal.service").write_text(
                "ExecStart=pal run --runtime-root /home/test/.pal\n", encoding="utf-8"
            )
            result = cli_mod._pick_service_name(Path("/home/test/.pal"))
            self.assertEqual(result, "pal.service")
        finally:
            cli_mod._SYSTEMD_USER_DIR = original
            shutil.rmtree(tmp, ignore_errors=True)

    def test_pick_service_name_conflict_uses_dedicated_name(self) -> None:
        from pal.wizard import cli as cli_mod

        tmp = Path(tempfile.mkdtemp(prefix="pal_svc_test_"))
        original = cli_mod._SYSTEMD_USER_DIR
        cli_mod._SYSTEMD_USER_DIR = tmp
        try:
            # pal.service points to a different runtime_root
            (tmp / "pal.service").write_text(
                "ExecStart=pal run --runtime-root /home/other/.pal\n", encoding="utf-8"
            )
            result = cli_mod._pick_service_name(Path("/home/test/.testpal"))
            self.assertEqual(result, "pal@testpal.service")
        finally:
            cli_mod._SYSTEMD_USER_DIR = original
            shutil.rmtree(tmp, ignore_errors=True)

    def test_generate_launchd_plist(self) -> None:
        from pal.wizard.cli import _generate_launchd_plist

        payload = _generate_launchd_plist(
            label="com.pal.test",
            pal_command=["/usr/local/bin/pal"],
            runtime_root=Path("/Users/test/.pal"),
        )

        self.assertEqual(payload["Label"], "com.pal.test")
        self.assertEqual(
            payload["ProgramArguments"],
            ["/usr/local/bin/pal", "run", "--runtime-root", "/Users/test/.pal"],
        )
        self.assertEqual(payload["RunAtLoad"], True)
        self.assertEqual(payload["KeepAlive"], {"SuccessfulExit": False})
        self.assertEqual(payload["WorkingDirectory"], "/Users/test/.pal")
        self.assertEqual(
            payload["EnvironmentVariables"],
            {
                "PYTHONUNBUFFERED": "1",
                "PAL_SERVICE_LOG_SINK": "macos_unified",
                "PAL_SERVICE_LOG_TAG": "com.pal.test",
            },
        )
        self.assertNotIn("StandardOutPath", payload)
        self.assertNotIn("StandardErrorPath", payload)

    def test_generate_launchd_plist_includes_proxy_environment(self) -> None:
        from pal.wizard.cli import _generate_launchd_plist

        payload = _generate_launchd_plist(
            label="com.pal.test",
            pal_command=["/usr/local/bin/pal"],
            runtime_root=Path("/Users/test/.pal"),
            environment={"PYTHONUNBUFFERED": "1", "HTTPS_PROXY": "http://127.0.0.1:8118"},
        )

        self.assertEqual(
            payload["EnvironmentVariables"],
            {
                "PYTHONUNBUFFERED": "1",
                "HTTPS_PROXY": "http://127.0.0.1:8118",
                "PAL_SERVICE_LOG_SINK": "macos_unified",
                "PAL_SERVICE_LOG_TAG": "com.pal.test",
            },
        )

    def test_pick_launchd_label_no_conflict(self) -> None:
        from pal.wizard import cli as cli_mod

        tmp = Path(tempfile.mkdtemp(prefix="pal_launchd_test_"))
        original = cli_mod._LAUNCHD_USER_DIR
        cli_mod._LAUNCHD_USER_DIR = tmp
        try:
            result = cli_mod._pick_launchd_label(Path("/Users/test/.pal"))
            self.assertEqual(result, "com.pal.runtime")
        finally:
            cli_mod._LAUNCHD_USER_DIR = original
            shutil.rmtree(tmp, ignore_errors=True)

    def test_pick_launchd_label_same_runtime_reuses(self) -> None:
        from pal.wizard import cli as cli_mod

        tmp = Path(tempfile.mkdtemp(prefix="pal_launchd_test_"))
        original = cli_mod._LAUNCHD_USER_DIR
        cli_mod._LAUNCHD_USER_DIR = tmp
        try:
            (tmp / "com.pal.runtime.plist").write_text(
                "<string>/Users/test/.pal</string>", encoding="utf-8"
            )
            result = cli_mod._pick_launchd_label(Path("/Users/test/.pal"))
            self.assertEqual(result, "com.pal.runtime")
        finally:
            cli_mod._LAUNCHD_USER_DIR = original
            shutil.rmtree(tmp, ignore_errors=True)

    def test_pick_launchd_label_conflict_uses_runtime_name(self) -> None:
        from pal.wizard import cli as cli_mod

        tmp = Path(tempfile.mkdtemp(prefix="pal_launchd_test_"))
        original = cli_mod._LAUNCHD_USER_DIR
        cli_mod._LAUNCHD_USER_DIR = tmp
        try:
            (tmp / "com.pal.runtime.plist").write_text(
                "<string>/Users/other/.pal</string>", encoding="utf-8"
            )
            result = cli_mod._pick_launchd_label(Path("/Users/test/work-pal"))
            self.assertEqual(result, "com.pal.work-pal")
        finally:
            cli_mod._LAUNCHD_USER_DIR = original
            shutil.rmtree(tmp, ignore_errors=True)

    def test_register_and_start_launchd_runs_launchctl_sequence(self) -> None:
        from pal.wizard import cli as cli_mod

        calls: list[list[str]] = []

        def fake_run(cmd: list[str], **kwargs: object) -> object:
            calls.append(cmd)
            return object()

        with patch.object(cli_mod, "_launchd_domain", return_value="gui/501"):
            with patch("subprocess.run", side_effect=fake_run):
                ok = cli_mod._register_and_start_launchd(
                    "com.pal.test",
                    Path("/Users/test/Library/LaunchAgents/com.pal.test.plist"),
                )

        self.assertTrue(ok)
        self.assertEqual(
            calls,
            [
                ["launchctl", "bootout", "gui/501/com.pal.test"],
                [
                    "launchctl",
                    "bootstrap",
                    "gui/501",
                    "/Users/test/Library/LaunchAgents/com.pal.test.plist",
                ],
                ["launchctl", "kickstart", "-k", "gui/501/com.pal.test"],
            ],
        )


class TestDependencyDoctor(unittest.TestCase):
    def test_dependency_check_blocking_only_for_required_missing_or_error(self) -> None:
        from pal.wizard.dependencies import WizardDependencyCheck

        self.assertTrue(WizardDependencyCheck("required", "Required", "missing", "missing", required=True).blocking)
        self.assertTrue(WizardDependencyCheck("required", "Required", "error", "error", required=True).blocking)
        self.assertFalse(WizardDependencyCheck("optional", "Optional", "warn", "warn", required=False).blocking)
        self.assertFalse(WizardDependencyCheck("ok", "OK", "ok", "ok", required=True).blocking)

    def test_dependency_doctor_exit_code_reflects_blocking_checks(self) -> None:
        from pal.wizard import cli as cli_mod
        from pal.wizard.dependencies import WizardDependencyCheck

        checks = (
            WizardDependencyCheck("ok", "OK", "ok", "ok"),
            WizardDependencyCheck("missing", "Missing", "missing", "missing", required=True, fix="install"),
        )
        with patch.object(cli_mod, "collect_dependency_checks", return_value=checks):
            with patch("sys.stdout", new=StringIO()):
                exit_code = cli_mod.run_dependency_doctor()

        self.assertEqual(exit_code, 2)

    def test_bunshin_sandbox_check_accepts_linux_bwrap(self) -> None:
        from pal.wizard import dependencies as dep_mod

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX": "1"}, clear=False):
            with patch.object(dep_mod.platform, "system", return_value="Linux"):
                with patch.object(dep_mod.shutil, "which", return_value="/usr/bin/bwrap"):
                    check = dep_mod._check_bunshin_sandbox()

        self.assertEqual(check.status, "ok")
        self.assertTrue(check.required)
        self.assertIn("bubblewrap", check.detail)

    def test_bunshin_sandbox_check_blocks_missing_linux_bwrap(self) -> None:
        from pal.wizard import dependencies as dep_mod

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX": "1"}, clear=False):
            with patch.object(dep_mod.platform, "system", return_value="Linux"):
                with patch.object(dep_mod.shutil, "which", return_value=None):
                    check = dep_mod._check_bunshin_sandbox()

        self.assertEqual(check.status, "missing")
        self.assertTrue(check.blocking)
        self.assertIn("sudo apt-get install bubblewrap", check.fix)

    def test_bunshin_sandbox_check_reports_macos_backend_as_unwired(self) -> None:
        from pal.wizard import dependencies as dep_mod

        env = {"PAL_BUNSHIN_SANDBOX": "1", "PAL_BUNSHIN_DOCKER_IMAGE": "pal-bunshin:latest"}
        with patch.dict(os.environ, env, clear=False):
            with patch.object(dep_mod.platform, "system", return_value="Darwin"):
                with patch.object(dep_mod.shutil, "which", return_value="/usr/local/bin/docker"):
                    check = dep_mod._check_bunshin_sandbox()

        self.assertEqual(check.status, "warn")
        self.assertFalse(check.required)
        self.assertIn("future macOS", check.detail)

    def test_proactive_manager_check_supports_launchd(self) -> None:
        from pal.wizard import dependencies as dep_mod

        with patch.object(dep_mod.platform, "system", return_value="Darwin"):
            with patch.object(dep_mod.shutil, "which", return_value="/bin/launchctl"):
                check = dep_mod._check_service_manager()

        self.assertEqual(check.status, "ok")
        self.assertIn("LaunchAgent", check.detail)

    def test_proactive_manager_check_warns_when_launchctl_missing(self) -> None:
        from pal.wizard import dependencies as dep_mod

        with patch.object(dep_mod.platform, "system", return_value="Darwin"):
            with patch.object(dep_mod.shutil, "which", return_value=None):
                check = dep_mod._check_service_manager()

        self.assertEqual(check.status, "warn")
        self.assertFalse(check.required)

    def test_chatgpt_identity_verification_dependency_is_required(self) -> None:
        from pal.wizard import dependencies as dep_mod

        with patch.object(dep_mod.importlib.util, "find_spec", return_value=None):
            check = dep_mod._check_python_package("PyJWT", "jwt", "ChatGPT identity verification")
        self.assertTrue(check.blocking)

    def test_jieba_package_check_is_required(self) -> None:
        from pal.wizard import dependencies as dep_mod

        with patch.object(dep_mod.importlib.util, "find_spec", return_value=None):
            check = dep_mod._check_python_package("jieba", "jieba", "Chinese FTS tokenization")

        self.assertEqual(check.check_id, "python.package.jieba")
        self.assertEqual(check.status, "missing")
        self.assertTrue(check.required)


if __name__ == "__main__":
    unittest.main()


class ThinkingLevelPromptTests(unittest.TestCase):
    def test_invalid_levels_and_default_are_reprompted_without_mapping(self) -> None:
        from pal.wizard.prompts import _prompt_thinking_levels

        answers = ["minimal,high", "low,high", "max", "low,high", "low"]
        with patch("pal.wizard.prompts.ask", side_effect=answers), patch("sys.stdout", new_callable=StringIO) as output:
            result = _prompt_thinking_levels(["low", "high"], "high", wire_shape="anthropic_messages")
        self.assertEqual(result, (["low", "high"], "low"))
        self.assertIn("Invalid thinking levels", output.getvalue())
        self.assertIn("Default thinking level", output.getvalue())


@unittest.skipUnless(os.name == "posix", "native local sockets require POSIX directory permissions")
def test_wizard_provisions_private_socket_root_without_changing_existing_permissions(tmp_path):
    root = tmp_path / "fresh"
    service = WizardService()

    def provision():
        service.provision_runtime(
            display_name="Socket test", runtime_root=root, db_filename="pal.sqlite3", pal_entrypoint="pal",
        )

    provision()
    assert root.stat().st_mode & 0o777 == 0o700
    root.chmod(0o750)
    provision()
    assert root.stat().st_mode & 0o777 == 0o750


class TestNativeModelBinding(unittest.TestCase):
    def test_shipped_bindings_are_explicit_and_leave_source_untouched(self):
        from dataclasses import replace
        from pal.wizard.prompts import _prompt_native_binding

        for shape, provider, caps, expected in (
            ("openai_completion", "example", {}, "default_assembly"),
            ("openai_response", "openai", {}, "default_assembly"),
            ("openai_response", "chatgpt", {"access_profile": "openai_chatgpt"}, "chatgpt_assembly"),
            ("gemini_interactions", "google", {}, "gemini_assembly"),
            ("gemini_interactions", "google", {"continuation_mode": "full"}, "default_assembly"),
            ("anthropic_messages", "anthropic", {}, "default_assembly"),
            ("anthropic_messages", "deepseek", {}, "deepseek_assembly"),
        ):
            with self.subTest(shape=shape, provider=provider, caps=caps):
                subscription = provider == "chatgpt"
                ep = replace(_make_collected().endpoints[0], provider=provider, wire_shape=shape,
                             auth_kind="oauth" if subscription else "api_key_ref",
                             transport="websocket" if subscription else "http", capabilities_blob=caps)
                with patch("pal.wizard.prompts._read_line", side_effect=["/path/to/image.so", ""]) as answers:
                    bound = _prompt_native_binding(ep)
                self.assertEqual(answers.call_count, 2)
                self.assertNotIn("native_model", caps)
                self.assertEqual(bound.capabilities_blob, {**caps, "native_model": {
                    "assembly": expected, "common_strategy": "common_strategies",
                    "replay_contract": f"pal.v1:{expected}:{shape}",
                }})

    def test_existing_image_is_not_replaced_or_inferred_from_provider(self):
        from pal.wizard.prompts import _prompt_native_binding

        ep = _make_collected().endpoints[0]
        ep.capabilities_blob = {"native_model": {"assembly": "private_image", "replay_contract": "private:v3"}}
        with patch("pal.wizard.prompts.ask", side_effect=AssertionError):
            self.assertIs(_prompt_native_binding(ep), ep)

    def test_no_generic_binding_for_unsupported_transport(self):
        from pal.wizard.prompts import _prompt_native_binding

        ep = _make_collected().endpoints[0]
        ep.transport = "websocket"
        with self.assertRaisesRegex(ValueError, "no bundled image"):
            _prompt_native_binding(ep)


class TestResidentProvisioning(unittest.TestCase):
    def test_previous_runtime_and_role_are_untouched(self):
        for entry in ("pal.sqlite3", "custom.sqlite3", "role_pack.json", "memory"):
            with self.subTest(entry=entry), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                (root / entry).touch()
                WizardService().initialize_new_resident(root)
                self.assertEqual(list(root.iterdir()), [root / entry])

    def test_operator_provider_selection_is_preserved_including_absence(self):
        for contents in (None, '{"modules":[]}'):
            with self.subTest(contents=contents), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                path = root / "config/native_tool_providers.json"
                path.parent.mkdir()
                if contents is not None:
                    path.write_text(contents)
                WizardService().initialize_new_resident(root)
                self.assertEqual(path.read_text() if path.exists() else None, contents)
                self.assertTrue((root / "memory/archive.sqlite3").is_file())

    def test_interactive_tool_groups_are_independent_and_first_run_only(self):
        import json
        from pal.wizard import prompts

        fixture = _make_collected()
        for local, memory in ((False, False), (True, False), (False, True), (True, True)):
            with self.subTest(local=local, memory=memory), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                with (
                    patch.object(prompts, "prompt_identity", return_value=fixture.identity),
                    patch.object(prompts, "prompt_llm_endpoints_with_current",
                                 return_value=(fixture.endpoints, fixture.active_endpoint_id)),
                    patch.object(prompts, "prompt_channel", return_value=fixture.channel),
                    patch.object(prompts, "prompt_memory_embedding", return_value=fixture.memory_embedding),
                    patch.object(prompts, "prompt_review", return_value=True),
                    patch.object(prompts, "ask_yes_no", side_effect=[local, memory]) as choices,
                ):
                    _, data = prompts.run_interactive_wizard(runtime_root=root)
                    self.assertEqual([call.args[1] for call in choices.call_args_list], [False, False])
                    WizardService().initialize_new_resident(root, tools=data.resident_tools)
                    manifest = root / "config/native_tool_providers.json"
                    modules = json.loads(manifest.read_text())["modules"]
                    self.assertEqual("pal.execution.native_tools" in modules, local)
                    self.assertEqual("pal.plugins_builtin.memory.native_mutations" in modules, memory)
                    _, second = prompts.run_interactive_wizard(runtime_root=root)
                    self.assertIsNone(second.resident_tools)

    def test_role_environment_cannot_inherit_first_run_choices(self):
        from pal.wizard.resident_tools import ResidentTools
        with tempfile.TemporaryDirectory() as directory, patch.dict(
            os.environ, {"PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN": "fixture"}
        ):
            root = Path(directory)
            WizardService().initialize_new_resident(root, tools=ResidentTools(True, True))
            self.assertEqual(list(root.iterdir()), [])
