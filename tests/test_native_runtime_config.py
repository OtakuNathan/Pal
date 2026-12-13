"""Typed native TOML startup configuration vs the independent portable loader."""
from __future__ import annotations

from dataclasses import asdict, fields
import tomllib

import pytest

from pal.core.native_runtime_config import ConfigLoadCode, ConfigFieldCode
from pal.core.runtime_config import RuntimeConfig
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_config_default_surface_matches_legacy(native_module, tmp_path):
    assert RuntimeConfig.load_native(None, native_module) == RuntimeConfig.load(None)
    assert RuntimeConfig.load_native(tmp_path, native_module) == RuntimeConfig.load(tmp_path)
    result = native_module.load_runtime_config(str(tmp_path / "config.toml"))
    assert result[0] == ConfigLoadCode.MISSING
    assert set(result[3]) == {field.name for field in fields(RuntimeConfig)} - {"runtime_root"}


def test_native_config_all_typed_fields_match_portable(native_module, tmp_path, monkeypatch):
    path = tmp_path / "config.toml"
    path.write_text("""
[read]
max_lines_to_read = "+1_024"
default_max_output_tokens = 8192
max_output_size_bytes = 131072.9
[budget]
default_max_result_size_chars = 99000
max_tool_result_tokens = 3456
active_tool_result_preview = 123
chars_per_token = "4.25"
context_margin_factor = 0.07
context_margin_cap = 16385
context_margin_min = 1001
fallback_max_output_tokens = 2048
[stagnation]
repeat_threshold = true
oscillation_window = 10
[llm]
base_retry_delay_ms = 1000
max_retry_delay_ms = 2250
stale_connection_settle_ms = 99
endpoint_retry_attempts = 5
compaction_retry_attempts = 4
max_output_recovery_attempts = 2
request_timeout_seconds = 90.5
compaction_timeout_seconds = 45
stream_wall_timeout_seconds = 1200
stream_cleanup_timeout_seconds = 1.5
wait_status_seconds = [600, "120", -1, 300, 120, "bad"]
[memory]
embedding_ollama_remote_base_urls = ["  alpha  ", "beta", "alpha", false, 0, "　gamma　"]
embedding_ollama_remote_base_url = "ignored"
embedding_ollama_local_base_url = "http://127.0.0.1:11434"
embedding_ollama_model_name = "模型"
embedding_model_revision = 2025-01-01
embedding_text_processing_version = "search_text_v2"
embedding_ollama_keep_alive = 5
embedding_ollama_remote_timeout_seconds = 3.5
embedding_ollama_local_timeout_seconds = 33
embedding_ollama_fallback_cooldown_seconds = 100
""", encoding="utf-8")
    expected = RuntimeConfig.load(tmp_path)
    assert expected.llm_wait_status_seconds == (120.0, 300.0, 600.0)
    assert expected.embedding_ollama_remote_base_urls == ("alpha", "beta", "gamma")
    assert expected.embedding_model_revision == "2025-01-01"
    def forbidden(*args, **kwargs):
        pytest.fail("native configuration called the portable TOML parser")
    monkeypatch.setattr(tomllib, "load", forbidden)
    actual = RuntimeConfig.load_native(tmp_path, native_module)
    assert asdict(actual) == asdict(expected)
    receipt = native_module.load_runtime_config(str(path))
    assert receipt[0] == ConfigLoadCode.LOADED
    assert receipt[4] == (("llm.wait_status_seconds", ConfigFieldCode.DROPPED_ENTRY),) * 2


@pytest.mark.parametrize("text", [
    "[memory]\nembedding_ollama_remote_base_url = 'one,two,one'",
    '[memory]\nembedding_ollama_remote_base_urls = "one,two,one"',
    "[memory]\nembedding_ollama_remote_base_urls = ['one', 42, true, false]",
    "[memory]\nembedding_ollama_remote_base_urls = 'a'\nembedding_ollama_keep_alive = 1.0",
    "[memory]\nembedding_model_revision = 2025-01-01T12:30:00.123456789Z",
    '[llm]\nwait_status_seconds = ["bad", -1, 0]',
    'budget = 42\n[llm]\nendpoint_retry_attempts = "+-1"',
    '[budget]\ndefault_max_result_size_chars = "not_a_number"',
    "this is not valid toml {{{{",
])
def test_native_config_legacy_normalization(native_module, tmp_path, text):
    (tmp_path / "config.toml").write_text(text, encoding="utf-8")
    assert RuntimeConfig.load_native(tmp_path, native_module) == RuntimeConfig.load(tmp_path)


def test_native_config_reports_parse_and_field_refusal(native_module, tmp_path, caplog):
    path = tmp_path / "config.toml"
    path.write_text("[invalid", encoding="utf-8")
    assert RuntimeConfig.load_native(tmp_path, native_module) == RuntimeConfig.load(tmp_path)
    receipt = native_module.load_runtime_config(str(path))
    assert receipt[0] == ConfigLoadCode.MALFORMED and receipt[1] > 0
    assert "malformed" in caplog.text
    path.write_text('[llm]\nrequest_timeout_seconds = inf\nendpoint_retry_attempts = "no"\n', encoding="utf-8")
    actual = RuntimeConfig.load_native(tmp_path, native_module)
    assert actual.llm_request_timeout_seconds == RuntimeConfig.defaults().llm_request_timeout_seconds
    assert actual.llm_endpoint_retry_attempts == RuntimeConfig.defaults().llm_endpoint_retry_attempts
    assert "invalid_value" in caplog.text


def test_native_runtime_configuration_owns_one_startup_revision(native_module, tmp_path, monkeypatch):
    from dataclasses import FrozenInstanceError
    from pal.core.native_runtime_config import NativeRuntimeConfiguration

    path = tmp_path / "config.toml"
    path.write_text('[read]\nmax_lines_to_read = 123\n[budget]\ncontext_margin_min = "invalid"\n')
    owner = NativeRuntimeConfiguration(native_module, str(path))
    original = owner.receipt()
    assert original[0] == ConfigLoadCode.LOADED
    assert original[3]["max_lines_to_read"] == 123
    assert original[4] == (("budget.context_margin_min", ConfigFieldCode.INVALID_VALUE),)
    view = RuntimeConfig(runtime_root=tmp_path, **owner.values())
    with pytest.raises(FrozenInstanceError):
        view.max_lines_to_read = 999
    detached = owner.values()
    detached["max_lines_to_read"] = 999
    path.write_text('[read]\nmax_lines_to_read = 456\n')

    def forbidden(*args, **kwargs):
        pytest.fail("startup configuration attempted a new file parse or portable fallback")

    with monkeypatch.context() as patch:
        patch.setattr(tomllib, "load", forbidden)
        patch.setattr(native_module, "load_runtime_config", forbidden)
        assert owner.receipt() == original
        assert owner.values()["max_lines_to_read"] == 123
        assert view.max_lines_to_read == 123
    next_owner = NativeRuntimeConfiguration(native_module, str(path))
    assert next_owner.values()["max_lines_to_read"] == 456


def test_native_runtime_configuration_owner_is_required():
    from types import SimpleNamespace
    from pal.core.native_runtime_config import NativeRuntimeConfiguration

    with pytest.raises(RuntimeError, match="configuration owner contract"):
        NativeRuntimeConfiguration(SimpleNamespace(RUNTIME_CONFIG_ENABLED=1), "")
