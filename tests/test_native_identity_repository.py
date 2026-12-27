"""Native identity SQLite ownership against the actual legacy schema."""
from __future__ import annotations

import sqlite3

import pytest

from pal.foundation.persistence import PalV2Database
from pal.identity.models import PalPersonaModel, UserPreferencesModel
from pal.identity.native_projection import NativeIdentityProjection
from pal.identity.native_repository import NativeIdentityRepository, NativeIdentityStorageError, StorageCode, StorageExtent
from pal.identity.repository import IdentityRepository
from pal.identity.service import IdentityService
from pal.identity.prompt import IdentityPromptFragmentProvider
from pal.shared.prompting import PromptAssemblyContext
from tests.native_identity_fixture import resident_fragments
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_identity_storage_legacy_parity(native_module, tmp_path, monkeypatch):
    path = tmp_path / "identity.sqlite"
    database = PalV2Database(path)
    database.initialize((PalPersonaModel, UserPreferencesModel))
    repository = NativeIdentityRepository(native_module, path)
    native = IdentityService(repository, native_projection=NativeIdentityProjection(native_module))
    legacy = IdentityRepository()
    try:
        assert repository.read_profiles() == (None, None)
        native.ensure_defaults()
        initial = native.refresh_projection()
        assert initial == IdentityService(legacy).refresh_projection()
        person = legacy.get_persona()
        prefs = legacy.get_user_preferences()
        assert person is not None and prefs is not None
        created = person.created_at, prefs.created_at

        # A legacy operator supplies user-authored configuration. The native
        # owner preserves nonblank fields, opaque JSON precision and timestamps.
        person.display_name = "Custom 中文🙂"
        person.language = "en"
        person.vibe = "\u3000"
        person.core_policy = []
        person.save()
        prefs.style_preference = "custom style"
        prefs.timezone = "UTC"
        prefs.preferences_blob = {"a": 2**90, "b": {"quoted": "a'b", "nested": [True, None]}}
        prefs.save()
        native.ensure_defaults()
        expected = IdentityService(legacy).refresh_projection()
        assert native.refresh_projection() == expected
        assert expected[0].display_name == "Custom 中文🙂"
        assert expected[0].language.startswith("Default to")
        assert expected[1].preferences_blob["a"] == 2**90
        assert (legacy.get_persona().created_at, legacy.get_user_preferences().created_at) == created

        portable_prompt = IdentityPromptFragmentProvider(IdentityService(legacy))
        native_prompt = IdentityPromptFragmentProvider(native)
        expected_prompt = portable_prompt.build_prompt_fragments(PromptAssemblyContext())
        assert native_prompt.build_prompt_fragments(PromptAssemblyContext()) == resident_fragments(expected_prompt)

        # The selected native service cannot fall back to the Python ORM.
        def forbidden(*args, **kwargs):
            pytest.fail("native identity operation invoked the legacy repository")
        with monkeypatch.context() as scoped:
            for method in ("get_persona", "get_user_preferences", "ensure_defaults", "update_user_preferences"):
                scoped.setattr(IdentityRepository, method, forbidden)
            native.ensure_defaults()
            assert native.update_preferences(timezone="Europe/London").timezone == "Europe/London"
            assert native.update_preferences(timezone=None).timezone == "Europe/London"
        assert legacy.get_user_preferences().timezone == "Europe/London"
        assert legacy.get_user_preferences().preferences_blob == expected[1].preferences_blob
    finally:
        native.close()
        database.close()

    with pytest.raises(NativeIdentityStorageError) as closed:
        repository.read_profiles()
    assert closed.value.status is StorageCode.UNAVAILABLE
    reopened = NativeIdentityRepository(native_module, path)
    try:
        assert reopened.read_profiles()[1].timezone == "Europe/London"
    finally:
        reopened.close()


def test_native_identity_defaults_are_atomic_on_second_table_refusal(native_module, tmp_path):
    path = tmp_path / "identity.sqlite"
    database = PalV2Database(path)
    database.initialize((PalPersonaModel, UserPreferencesModel))
    repository = NativeIdentityRepository(native_module, path)
    try:
        with sqlite3.connect(path) as sql:
            sql.execute("CREATE TRIGGER refuse_fixture BEFORE INSERT ON user_preferences "
                        "BEGIN SELECT RAISE(ABORT,'fixture'); END")
        with pytest.raises(NativeIdentityStorageError) as error:
            repository.ensure_defaults()
        assert error.value.status is StorageCode.STORAGE and error.value.extent is StorageExtent.NOT_APPLIED
        assert repository.read_profiles() == (None, None)
        with sqlite3.connect(path) as sql:
            sql.execute("DROP TRIGGER refuse_fixture")
        repository.ensure_defaults()
        assert all(repository.read_profiles())
    finally:
        repository.close()
        database.close()


def test_native_identity_bind_refuses_missing_database_without_creation(native_module, tmp_path):
    path = tmp_path / "missing.sqlite"
    with pytest.raises(NativeIdentityStorageError) as error:
        NativeIdentityRepository(native_module, path)
    assert error.value.status is StorageCode.STORAGE
    assert not path.exists()


def test_native_identity_initial_defaults_match_independent_legacy_database(native_module, tmp_path):
    legacy_db = PalV2Database(tmp_path / "legacy.sqlite")
    legacy_db.initialize((PalPersonaModel, UserPreferencesModel))
    try:
        legacy_service = IdentityService(IdentityRepository())
        legacy_service.ensure_defaults()
        expected = legacy_service.refresh_projection()
        expected_fragments = IdentityPromptFragmentProvider(legacy_service).build_prompt_fragments(PromptAssemblyContext())
    finally:
        legacy_db.close()

    native_db = PalV2Database(tmp_path / "native.sqlite")
    native_db.initialize((PalPersonaModel, UserPreferencesModel))
    repository = NativeIdentityRepository(native_module, native_db.db_path)
    service = IdentityService(repository, native_projection=NativeIdentityProjection(native_module))
    try:
        service.ensure_defaults()
        assert service.refresh_projection() == expected
        assert IdentityPromptFragmentProvider(service).build_prompt_fragments(PromptAssemblyContext()) == resident_fragments(expected_fragments)
        with sqlite3.connect(native_db.db_path) as sql:
            before = sql.execute("SELECT updated_at FROM pal_personas").fetchone(), sql.execute(
                "SELECT updated_at FROM user_preferences").fetchone()
        service.ensure_defaults()
        with sqlite3.connect(native_db.db_path) as sql:
            assert before == (sql.execute("SELECT updated_at FROM pal_personas").fetchone(),
                              sql.execute("SELECT updated_at FROM user_preferences").fetchone())
    finally:
        service.close()
        native_db.close()


def test_complete_native_identity_owner_value_and_prompt_parity(native_module, tmp_path, monkeypatch):
    import json
    import random
    import struct
    import math
    from pal.identity.native_service import NativeIdentityService

    path = tmp_path / "identity.sqlite"
    database = PalV2Database(path)
    database.initialize((PalPersonaModel, UserPreferencesModel))
    service = NativeIdentityService(native_module, path)
    legacy = IdentityService(IdentityRepository())
    try:
        assert service.refresh_projection() == (None, None)
        service.ensure_defaults()
        assert service.refresh_projection() == legacy.refresh_projection()
        rng = random.Random(515)
        floats = [struct.unpack("d", rng.randbytes(8))[0] for _ in range(200)]
        data = {"wide": 2**1000, "unicode": "\u3000中文🙂\u3000", "nested": {
            "quote": "'both\"quotes", "space": ["\u00a0", "\u200b", "\u2028", "\x00", "\n", "\t", "\x7f"],
            "unicode": ["中文", "\U0001f600", "\U000e0001"], "none": None, "truth": True, "false": False,
            "numbers": [-0.0, 1e-5, 1e-4, 1e15, 1e16, 1e99, 2**90, *[x for x in floats if math.isfinite(x)]],
        }, "empty": "  ", "null": None}
        prefs = IdentityRepository().get_user_preferences()
        prefs.preferences_blob = data
        prefs.save()
        expected = legacy.refresh_projection()
        assert service.refresh_projection() == expected
        portable = IdentityPromptFragmentProvider(legacy)
        actual = IdentityPromptFragmentProvider(service)
        context = PromptAssemblyContext()
        assert actual.build_prompt_fragments(context) == resident_fragments(portable.build_prompt_fragments(context))
        pinned = service.native_prompt_projection("", refresh=True)[0]
        with sqlite3.connect(path) as connection:
            connection.execute("UPDATE pal_personas SET display_name=?", ("New identity",))
        assert service.native_prompt_projection(pinned, refresh=True)[0] == pinned
        service.refresh_projection()
        assert service.native_prompt_projection(pinned, refresh=False)[0] == pinned
        assert "New identity" in service.native_prompt_projection(pinned, refresh=True)[0]

        def forbidden(*args, **kwargs):
            pytest.fail("selected native identity used a Python business owner")

        with monkeypatch.context() as patch:
            for method in ("get_persona", "get_user_preferences", "ensure_defaults", "update_user_preferences"):
                patch.setattr(IdentityRepository, method, forbidden)
            patch.setattr(NativeIdentityRepository, "read_profiles", forbidden)
            patch.setattr(NativeIdentityProjection, "publish", forbidden)
            service.ensure_defaults()
            assert service.update_preferences(timezone="Europe/London").preferences_blob == data
            patch.setattr("pal.identity.native_service.decode_snapshot", forbidden)
            assert "Timezone: Europe/London" in actual.build_prompt_fragments(context)[1].content

        with sqlite3.connect(path) as connection:
            connection.execute("UPDATE user_preferences SET preferences_blob=?", ("invalid",))
        with pytest.raises(NativeIdentityStorageError) as invalid:
            service.refresh_projection()
        assert invalid.value.status is StorageCode.INVALID
        assert invalid.value.extent is StorageExtent.NOT_APPLIED
        assert service.get_preferences().preferences_blob == data
        with pytest.raises(NativeIdentityStorageError) as committed:
            service.update_preferences(timezone="UTC")
        assert committed.value.status is StorageCode.INVALID
        assert committed.value.extent is StorageExtent.COMMITTED
        assert service.get_preferences().timezone == "Europe/London"
        with sqlite3.connect(path) as connection:
            connection.execute("UPDATE user_preferences SET preferences_blob=?", (json.dumps(data),))
        assert service.refresh_projection()[1].timezone == "UTC"
    finally:
        service.close()
        database.close()
    with pytest.raises(NativeIdentityStorageError) as closed:
        service.get_persona()
    assert closed.value.status is StorageCode.UNAVAILABLE
