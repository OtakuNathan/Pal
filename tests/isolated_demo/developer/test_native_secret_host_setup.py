"""Cold host capability configuration, not an LLM credential or paid probe."""
import pytest

from pal.llm.native_model_service import NativeEndpointConfig, NativeModelError, NativeModelHost
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_secret_store_is_a_once_bound_host_capability(native_module, tmp_path):
    host = NativeModelHost(native_module)
    other = tmp_path / "other"
    other.mkdir()
    try:
        if not host.supports_secret_store:
            pytest.skip("native secret mechanism not enabled")
        assert not host.secret_store_configured
        host.configure_secrets(tmp_path)
        host.configure_secrets(tmp_path)
        assert host.secret_store_configured
        with pytest.raises(NativeModelError) as refused:
            host.configure_secrets(other)
        assert "already configured" in refused.value.failure.diagnostic
        assert not (tmp_path / "secrets.json").exists()
        assert not (tmp_path / "secrets.json.lock").exists()
        assert host.shutdown()
    finally:
        host.close()


def test_native_secret_store_cannot_be_added_to_existing_model_generation(native_module, tmp_path):
    host = NativeModelHost(native_module)
    try:
        if not host.supports_secret_store:
            pytest.skip("native secret mechanism not enabled")
        host.mount(NativeEndpointConfig("fixture", "model", "http://127.0.0.1:1/v1", "openai_response", "fixture", direct=True))
        with pytest.raises(NativeModelError) as refused:
            host.configure_secrets(tmp_path)
        assert "before model publication" in refused.value.failure.diagnostic
        assert not host.secret_store_configured
        assert host.shutdown()
    finally:
        host.close()
