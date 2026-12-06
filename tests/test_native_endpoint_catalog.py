"""Native endpoint inventory against the actual legacy DB contract."""
from __future__ import annotations

from dataclasses import FrozenInstanceError
import sqlite3

import pytest

from pal.foundation.persistence import PalV2Database
from pal.llm.endpoint_spec import LLMEndpointSpec, LLMEndpointSpecError
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.native_endpoint_catalog import NativeLLMEndpointRepository, NativeEndpointCatalogError
from pal.llm.native_model_service import NativeModelHost
from pal.llm.native_settings import NativeRuntimeSettingsRepository, SettingsCode
from pal.llm.repository import LLMEndpointRepository
from pal.llm.runtime import EndpointResolver
from tests.test_native_live_bridge import native_module  # noqa: F401


def fixture_endpoint(repository, model, *, provider="openai", shape="openai_response", priority=0, enabled=True, **changes):
    return repository.upsert(
        provider=provider, model_id=model, wire_shape=shape,
        base_url="https://example.invalid/v1", auth_kind="api_key_ref", credential_ref="FIXTURE_KEY",
        thinking_levels_blob=["off"], default_thinking_level="off", priority=priority, enabled=enabled,
        **changes,
    )


def test_native_catalog_legacy_order_and_immutable_snapshot(native_module, tmp_path, monkeypatch):
    database = PalV2Database(tmp_path / "models.sqlite")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
    legacy = LLMEndpointRepository()
    host = NativeModelHost(native_module)
    try:
        fixture_endpoint(legacy, "z", priority=2, display_name="测试 🙂", notes="opaque",
                         context_window=100000, max_output_tokens=1200)
        fixture_endpoint(legacy, "a", priority=0, capabilities_blob={"catalog_extension": {"large": 2**90}})
        fixture_endpoint(legacy, "b", provider="deepseek", shape="openai_completion", priority=0)
        fixture_endpoint(legacy, "disabled", priority=-1, enabled=False)
        expected = [LLMEndpointSpec.from_value(value).to_payload() for value in legacy.list_enabled()]
        all_expected = [LLMEndpointSpec.from_value(value).to_payload() for value in legacy.list_all()]
        NativeRuntimeSettingsRepository(host, database.db_path)
        repository = NativeLLMEndpointRepository(host)
        assert [item.to_payload() for item in repository.list_all()] == all_expected
        def forbidden(*args, **kwargs):
            pytest.fail("native endpoint catalogue read the Python ORM")
        with monkeypatch.context() as scoped:
            scoped.setattr(LLMEndpointRepository, "list_enabled", forbidden)
            resolver = EndpointResolver(repository=repository)
            assert [value.to_payload() for value in resolver.endpoints] == expected
            assert all(isinstance(value, LLMEndpointSpec) and LLMEndpointSpec.from_value(value) is value
                       for value in resolver.endpoints)
            with pytest.raises(FrozenInstanceError):
                resolver.endpoints[0].priority = 99

        old = resolver.endpoints
        with sqlite3.connect(database.db_path) as connection:
            connection.execute("UPDATE llm_endpoints SET priority=-10, notes='new' WHERE endpoint_id='openai-z'")
        new = resolver.refresh()
        assert new[0].endpoint_id == "openai-z" and new[0].notes == "new"
        assert old[-1].endpoint_id == "openai-z" and old[-1].notes == "opaque"

        # Storage or JSON errors do not publish a partial candidate.
        with sqlite3.connect(database.db_path) as connection:
            connection.execute("UPDATE llm_endpoints SET priority='invalid' WHERE endpoint_id='openai-a'")
        with pytest.raises(NativeEndpointCatalogError) as error:
            resolver.refresh()
        assert error.value.status is SettingsCode.INVALID
        assert resolver.endpoints is new
        with sqlite3.connect(database.db_path) as connection:
            connection.execute("UPDATE llm_endpoints SET priority=0, capabilities_blob='not json' WHERE endpoint_id='openai-a'")
        with pytest.raises(LLMEndpointSpecError, match="invalid JSON"):
            resolver.refresh()
        assert resolver.endpoints is new
        # The disabled inventory is not parsed when reading enabled rows.
        with sqlite3.connect(database.db_path) as connection:
            connection.execute("UPDATE llm_endpoints SET enabled=0 WHERE endpoint_id='openai-a'")
        assert {row.endpoint_id for row in resolver.refresh()} == {"openai-z", "deepseek-b"}
    finally:
        host.close()
        database.close()


def test_native_catalog_unconfigured_host_refuses(native_module):
    host = NativeModelHost(native_module)
    try:
        repository = NativeLLMEndpointRepository(host)
        with pytest.raises(NativeEndpointCatalogError) as error:
            repository.list_enabled()
        assert error.value.status is SettingsCode.UNAVAILABLE
    finally:
        host.close()


def test_sealed_endpoint_metadata_payload_is_explicit_and_detached():
    from dataclasses import asdict
    from pal.llm.contracts import LLMMetadata
    from pal.shared.json_values import freeze_json_mapping

    capabilities = {"nested": {"items": [1, "中文"]}}
    legacy = LLMMetadata(endpoint_id="fixture", capabilities=capabilities,
                         replay_compatible_bindings=[["shape", "endpoint", "model"]],
                         effort_append_from={"high": ("low",)})
    native = LLMMetadata(endpoint_id="fixture", capabilities=dict(freeze_json_mapping(capabilities)),
                         replay_compatible_bindings=[["shape", "endpoint", "model"]],
                         effort_append_from={"high": ("low",)})
    payload = native.to_payload()
    assert payload == asdict(legacy) == legacy.to_payload()
    assert tuple(payload) == tuple(asdict(legacy))
    payload["capabilities"]["nested"]["items"].append("changed")
    assert native.to_payload()["capabilities"] == capabilities
    assert "effort_append_from" not in LLMMetadata().to_payload()
