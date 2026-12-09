"""Typed Native plugin data values; no actual plugin code loading is involved."""
from dataclasses import asdict
import sqlite3

import pytest

from pal.foundation.persistence import PalV2Database
from pal.llm.models import PalRuntimeSettingModel
from pal.plugins.models import PluginBundleModel
from pal.plugins.native_data import NativePluginDataFactory, BundleRecord
from pal.plugins.repository import PluginBundleRepository
from pal.plugins.settings import PluginSettings
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def factory(native_module):
    return NativePluginDataFactory(native_module)


def setup_db(root):
    db = PalV2Database(root / "pal.sqlite3")
    db.initialize((PluginBundleModel, PalRuntimeSettingModel))
    return db


def normalize(value):
    if value is None:
        return None
    if isinstance(value, BundleRecord):
        return asdict(value)
    return {name: getattr(value, name) for name in BundleRecord.__dataclass_fields__}


def test_native_plugin_data_matches_portable_values(factory, tmp_path, monkeypatch):
    result = []
    for module in ("pal.plugins.repository", "pal.plugins.settings", "pal.plugins.native_data"):
        monkeypatch.setattr(module + ".utc_now", lambda: "fixture-time")
    for native in (False, True):
        root = tmp_path / str(native)
        db = setup_db(root)
        data = factory(db.db_path) if native else None
        repo = data.repository if data is not None else PluginBundleRepository()
        preferences = data.preferences if data is not None else PluginSettings(root)
        try:
            row = repo.upsert_discovered(plugin_id="fixture-茶", entrypoint="record:unmounted", version="1",
                                         filesystem_path="private-record", enabled_by_default=False)
            observations = [normalize(row)]
            config = {"label": "茶", "wide": 2**140 + 17, "nested": {"list": [None, False, 1]}}
            observations.append(normalize(repo.set_config(row.plugin_id, config)))
            observations.append(normalize(repo.set_load_status(row.plugin_id, status="fixture_error", error_text="fixture")))
            observations.append(normalize(repo.upsert_discovered(plugin_id=row.plugin_id, entrypoint="record:changed",
                version="2", filesystem_path="private-record", enabled_by_default=True)))
            assert not repo.list_enabled()
            observations.append(normalize(repo.set_enabled(row.plugin_id, True)))
            observations.append(normalize(repo.set_attached(row.plugin_id, True)))
            observations.append(normalize(repo.set_enabled(row.plugin_id, False)))
            observations.append(normalize(repo.set_attached(row.plugin_id, False)))
            observations.append(normalize(repo.set_config("missing", config)))
            preferences.set("plugin.retained:fixture", config)
            observations.append(preferences.get("plugin.retained:fixture"))
            preferences.set("plugin.enabled:fixture", None)
            observations.append(preferences.get("plugin.enabled:fixture"))
            preferences.set("plugin.enabled:fixture", False)
            observations.append(preferences.get("plugin.enabled:fixture"))
            preferences.delete("plugin.enabled:fixture")
            observations.append(preferences.get("plugin.enabled:fixture"))
            observations.append([normalize(row) for row in repo.list_all()])
            repo.delete(row.plugin_id)
            observations.append(repo.list_all())
            result.append(observations)
        finally:
            if data is not None:
                data.close()
            db.close()
    assert result[0] == result[1]


def test_plugin_data_rollback_handoff_and_close(factory, tmp_path):
    db = setup_db(tmp_path)
    data = factory(db.db_path)
    repo = data.repository
    try:
        row = repo.upsert_discovered(plugin_id="fixture", entrypoint="", version="1", filesystem_path="record", enabled_by_default=False)
        with sqlite3.connect(db.db_path) as sql:
            sql.execute("CREATE TRIGGER invalid_plugin_record AFTER UPDATE ON plugin_bundles "
                        "BEGIN UPDATE plugin_bundles SET config_blob='[]' WHERE plugin_id=NEW.plugin_id; END")
        with pytest.raises(RuntimeError, match="extent=2"):
            repo.set_load_status(row.plugin_id, status="failed")
        with sqlite3.connect(db.db_path) as sql:
            sql.execute("DROP TRIGGER invalid_plugin_record")
        assert repo.get(row.plugin_id) == row
        assert normalize(PluginBundleRepository().get(row.plugin_id)) == asdict(row)
        PluginBundleRepository().set_config(row.plugin_id, {"opaque": 2**150})
        assert repo.get(row.plugin_id).config_blob == {"opaque": 2**150}
        with pytest.raises(RuntimeError):
            data.preferences.set("unrelated.key", True)
    finally:
        data.close()
        db.close()
    with pytest.raises(RuntimeError, match="closed"):
        repo.get("fixture")
    absent = tmp_path / "absent.sqlite3"
    with pytest.raises(RuntimeError):
        factory(absent)
    assert not absent.exists()


def test_plugin_data_factory_is_cold_and_pins_constructor(native_module, tmp_path, monkeypatch):
    factory = NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_DATA_ENABLED", 0)
    monkeypatch.setattr(native_module, "PluginData", None)
    with pytest.raises(RuntimeError, match="contract unavailable"):
        NativePluginDataFactory(native_module)
    db = setup_db(tmp_path)
    try:
        data = factory(db.db_path)
        assert data.repository.list_all() == []
        data.close()
    finally:
        db.close()
