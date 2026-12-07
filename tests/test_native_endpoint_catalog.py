"""Native endpoint inventory against the actual legacy DB contract."""
from __future__ import annotations

from dataclasses import FrozenInstanceError
from types import SimpleNamespace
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
        with monkeypatch.context() as scoped:
            def no_parse(*args, **kwargs):
                pytest.fail("unchanged native endpoint materialized its JSON columns")
            scoped.setattr("pal.llm.native_endpoint_catalog.json", SimpleNamespace(loads=no_parse))
            warm = resolver.refresh()
            assert all(after is before for after, before in zip(warm, old))
        with sqlite3.connect(database.db_path) as connection:
            connection.execute("UPDATE llm_endpoints SET priority=-10, notes='new' WHERE endpoint_id='openai-z'")
        new = resolver.refresh()
        assert new[0].endpoint_id == "openai-z" and new[0].notes == "new"
        assert old[-1].endpoint_id == "openai-z" and old[-1].notes == "opaque"
        previous = {row.endpoint_id: row for row in old}
        assert new[0] is not previous["openai-z"]
        assert all(row is previous[row.endpoint_id] for row in new[1:])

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
        remaining = resolver.refresh()
        assert {row.endpoint_id for row in remaining} == {"openai-z", "deepseek-b"}
        previous = {row.endpoint_id: row for row in new}
        assert all(row is previous[row.endpoint_id] for row in remaining)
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


def test_native_catalog_revision_receipts_are_exact_and_bounded(native_module, tmp_path):
    import json

    database = PalV2Database(tmp_path / "catalog.sqlite")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
    legacy = LLMEndpointRepository()
    host = NativeModelHost(native_module)
    try:
        fixture_endpoint(legacy, "a", capabilities_blob={"only": 2**90})
        fixture_endpoint(legacy, "b")
        NativeRuntimeSettingsRepository(host, database.db_path)
        def inventory(known=(), enabled=True):
            code, sqlite_code, diagnostic, rows = host.read_endpoint_catalog_revision((enabled, known))
            assert (code, sqlite_code, diagnostic) == (SettingsCode.OK, 0, "")
            return rows
        first = inventory()
        keys = tuple((identity, token) for identity, token, _ in first)
        assert all(row is not None for _, _, row in first)
        assert inventory(keys) == tuple((identity, token, None) for identity, token in keys)
        refused = host.read_endpoint_catalog_revision((True, (keys[0], keys[0])))
        assert refused[0] == SettingsCode.INVALID and not refused[3]
        assert inventory(keys) == tuple((identity, token, None) for identity, token in keys)
        # Even a raw JSON spelling change invalidates the exact revision.
        with sqlite3.connect(database.db_path) as connection:
            connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='openai-a'",
                               ("  " + json.dumps({"only": 2**90}) + "\n",))
        next_rows = inventory(keys)
        assert next_rows[0][0] == "openai-a" and next_rows[0][1] != keys[0][1] and next_rows[0][2] is not None
        assert next_rows[1] == (*keys[1], None)
        next_keys = tuple((identity, token) for identity, token, _ in next_rows)
        # Over-budget raw rows remain readable, but are not retained.
        with sqlite3.connect(database.db_path) as connection:
            connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='openai-a'",
                               (json.dumps({"opaque": "x" * (4 * 1024 * 1024)}),))
        large = inventory(next_keys)
        assert large[0][2] is not None
        warm = inventory(tuple((identity, token) for identity, token, _ in large))
        assert warm[0][2] is not None and warm[0][1] != large[0][1]
        assert warm[1] == (*keys[1], None)
    finally:
        host.close()
        database.close()
