"""Selected role cold model data ownership, with no provider calls."""
from __future__ import annotations

from types import SimpleNamespace

import pytest

from pal.bunshin.native_role_model_data import NativeRoleModelData
from pal.bunshin.runner_components.runtime_build import build_role_llm
from pal.core.runtime_config import RuntimeConfig
from pal.foundation import PalV2Database
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from tests.test_native_endpoint_catalog import fixture_endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def role_db(tmp_path):
    db = PalV2Database(tmp_path / "role.sqlite3")
    db.initialize([LLMEndpointModel, PalRuntimeSettingModel])
    try:
        yield db
    finally:
        db.close()


def test_role_model_capture_matches_existing_catalogue_and_settings(native_module, role_db):
    portable = LLMEndpointRepository()
    settings = RuntimeSettingRepository()
    second = fixture_endpoint(portable, "second", priority=5, context_window=8000)
    first = fixture_endpoint(portable, "first", priority=1, capabilities_blob={"extension": {"wide": 2**90}})
    disabled = fixture_endpoint(portable, "disabled", enabled=False, priority=-1)
    settings.set_active_llm_endpoint_id(second.endpoint_id)
    settings.set_think_level(first.endpoint_id, "off")
    settings.set("opaque_fixture", "value")
    native = NativeRoleModelData(native_module, role_db.db_path)
    capture = native.capture()
    assert [LLMEndpointSpec.from_value(item).to_payload() for item in capture.endpoints] == [
        LLMEndpointSpec.from_value(item).to_payload() for item in portable.list_enabled()]
    assert capture.settings == {"active_llm_endpoint_id": second.endpoint_id,
                                f"think_level:{first.endpoint_id}": "off",
                                f"think_level:{second.endpoint_id}": None}
    assert [LLMEndpointSpec.from_value(item).to_payload() for item in native.endpoint_repository.list_all()] == [
        LLMEndpointSpec.from_value(item).to_payload() for item in portable.list_all()]
    assert native.endpoint_repository.get(disabled.endpoint_id).enabled is False
    assert native.endpoint_repository.get("missing") is None
    assert native.settings_repository.get("opaque_fixture") == "value"
    assert native.settings_repository.get("missing") is None
    with pytest.raises(PermissionError, match="read-only"):
        native.settings_repository.set("active_llm_endpoint_id", first.endpoint_id)
    with pytest.raises(PermissionError, match="read-only"):
        native.endpoint_repository.delete(disabled.endpoint_id)
    assert settings.get_active_llm_endpoint_id() == second.endpoint_id


def test_selected_role_llm_uses_captured_configuration_without_orm(native_module, role_db, monkeypatch):
    portable = LLMEndpointRepository()
    source = RuntimeSettingRepository()
    endpoint = fixture_endpoint(portable, "role", priority=1, context_window=1000, max_output_tokens=500)
    source.set_active_llm_endpoint_id(endpoint.endpoint_id)
    source.set_think_level(endpoint.endpoint_id, "off")
    data = NativeRoleModelData(native_module, role_db.db_path)
    capture = data.capture()
    # Changes after capture must not replace the role's already-bound
    # settings during cold composition. Its later explicit refresh is live.
    source.set_active_llm_endpoint_id("different")
    source.set_think_level(endpoint.endpoint_id, "new")
    monkeypatch.setenv("PAL_BUNSHIN_NATIVE_MODEL_RPC", "1")
    from pal.bunshin import llm_semantic_client

    def forbidden(*a, **kw):
        pytest.fail("selected model data crossed ORM or model transport")

    monkeypatch.setattr(llm_semantic_client.ManagerSemanticInvoker, "_client", forbidden)
    with monkeypatch.context() as patch:
        patch.setattr(LLMEndpointRepository, "list_enabled", forbidden)
        patch.setattr(RuntimeSettingRepository, "get", forbidden)
        patch.setattr(data.endpoint_repository, "list_enabled", forbidden)
        patch.setattr(data.settings_repository, "get", forbidden)
        from pal.llm.repository import RuntimeSettingSnapshot
        patch.setattr(RuntimeSettingSnapshot, "__post_init__", forbidden)
        runtime = build_role_llm(llm_authority="manager_proxy", runtime_root=role_db.db_path.parent,
            run_id="private-fixture", llm_repository=data.endpoint_repository, settings=data.settings_repository,
            config=RuntimeConfig.defaults(), role_model_capture=capture, native_role_model=data, max_output_tokens_override=400)
        try:
            assert runtime.endpoint_resolver.endpoints[0].max_output_tokens == 400
            from pal.bunshin.native_role_settings import NativeRoleSettingsSnapshot
            local = runtime.settings_repository
            assert isinstance(local, NativeRoleSettingsSnapshot)
            assert local.get_active_llm_endpoint_id() == endpoint.endpoint_id
            assert local.get_think_level(endpoint.endpoint_id) == "off"
            local.set_think_level(endpoint.endpoint_id, "local")
            assert local.get_think_level(endpoint.endpoint_id) == "local"
        finally:
            runtime.close()
    assert source.get_think_level(endpoint.endpoint_id) == "new"


def test_empty_role_catalogue_is_a_real_capture_and_missing_schema_refuses(native_module, role_db, tmp_path):
    from pal.bunshin.llm_output_budget import BunshinEndpointResolver
    data = NativeRoleModelData(native_module, role_db.db_path)
    capture = data.capture()
    assert capture.endpoints == () and capture.settings == {"active_llm_endpoint_id": None}
    # A newly added catalogue row is not retroactively part of the capture.
    fixture_endpoint(LLMEndpointRepository(), "later")
    resolver = BunshinEndpointResolver(repository=data.endpoint_repository, initial_capture=capture.endpoints)
    assert resolver.endpoints == ()
    assert len(resolver.refresh()) == 1
    path = tmp_path / "absent.sqlite"
    with pytest.raises(RuntimeError):
        NativeRoleModelData(native_module, path)
    assert not path.exists()
    with pytest.raises(RuntimeError, match="contract unavailable"):
        NativeRoleModelData(SimpleNamespace(), role_db.db_path)


def test_role_capture_has_one_sqlite_snapshot_under_concurrent_configuration_edits(native_module, role_db):
    from threading import Event, Thread
    import sqlite3

    portable = LLMEndpointRepository()
    source = RuntimeSettingRepository()
    first = fixture_endpoint(portable, "a")
    second = fixture_endpoint(portable, "b", enabled=False)
    ids = (first.endpoint_id, second.endpoint_id)
    source.set_active_llm_endpoint_id(ids[0])
    source.set_think_level(ids[0], "off")
    source.set_think_level(ids[1], "off")
    data = NativeRoleModelData(native_module, role_db.db_path)
    begun, stop = Event(), Event()
    errors = []

    def change():
        try:
            with sqlite3.connect(role_db.db_path, timeout=10) as db:
                begun.set()
                while not stop.is_set():
                    for identity in ids:
                        with db:
                            db.execute("UPDATE llm_endpoints SET enabled=(endpoint_id=?)", (identity,))
                            db.execute("UPDATE pal_runtime_settings SET setting_value=? WHERE setting_key='active_llm_endpoint_id'", (identity,))
                        if stop.is_set():
                            break
        except Exception as exc:
            errors.append(exc)
            begun.set()

    thread = Thread(target=change)
    thread.start()
    try:
        assert begun.wait(5)
        for _ in range(40):
            capture = data.capture()
            assert len(capture.endpoints) == 1
            identity = capture.endpoints[0].endpoint_id
            assert capture.settings == {"active_llm_endpoint_id": identity, f"think_level:{identity}": "off"}
    finally:
        stop.set()
        thread.join(10)
    assert not thread.is_alive() and not errors


def test_role_local_settings_native_transactions_refresh_and_thread_custody(native_module, role_db):
    from threading import Thread
    from pal.llm.native_settings import NativeSettingsError, SettingsCode
    from pal.bunshin.native_role_settings import NativeRoleSettingsSnapshot

    source = RuntimeSettingRepository()
    endpoint = fixture_endpoint(LLMEndpointRepository(), "local")
    source.set_active_llm_endpoint_id(endpoint.endpoint_id)
    source.set_think_level(endpoint.endpoint_id, "off")
    source.set("extra", "host")
    data = NativeRoleModelData(native_module, role_db.db_path)
    capture = data.capture()
    local = data.local_settings(capture)
    assert isinstance(local, NativeRoleSettingsSnapshot)
    try:
        assert local.get_active_llm_endpoint_id() == endpoint.endpoint_id
        assert local.get_think_level(endpoint.endpoint_id) == "off"
        assert local.get("extra") == "host"
        source.set("extra", "changed")
        assert local.get("extra") == "host"
        with local.selection_transaction():
            local.set("extra", "outer")
            errors = []
            def other_thread():
                try:
                    local.set("extra", "unexpected")
                except NativeSettingsError as error:
                    errors.append(error.status)
            worker = Thread(target=other_thread)
            worker.start()
            worker.join(5)
            assert not worker.is_alive() and errors == [SettingsCode.BUSY]
            with pytest.raises(RuntimeError, match="fixture abort"):
                with local.selection_transaction():
                    local.set("extra", "inner")
                    local.set("new", "temporary")
                    raise RuntimeError("fixture abort")
            assert local.get("extra") == "outer" and local.get("new") is None
            with local.selection_transaction():
                local.set("extra", "committed")
            assert local.get("extra") == "committed"
        assert local.get("extra") == "committed"
        assert source.get("extra") == "changed"
        with pytest.raises(RuntimeError, match="outer abort"):
            with local.selection_transaction():
                local.set("extra", "discard")
                raise RuntimeError("outer abort")
        assert local.get("extra") == "committed"
        patch = local.patch_snapshot(("extra", "new"), (("extra", "private"), ("new", "new value")))
        assert patch.previous == (("extra", "committed"), ("new", None))
        assert patch.current == (("extra", "private"), ("new", "new value"))
        assert local.delete("new") and not local.delete("new")
        assert local.get("new") is None and source.get("new") is None
        local.set_think_level(endpoint.endpoint_id, "local")
        local.refresh()
        assert local.get_think_level(endpoint.endpoint_id) == "off"
        assert local.get("extra") == "changed"
    finally:
        local.close()
    with pytest.raises(NativeSettingsError) as refused:
        local.get("extra")
    assert refused.value.status is SettingsCode.UNAVAILABLE
    other = NativeRoleModelData(native_module, role_db.db_path)
    with pytest.raises(ValueError, match="different owner"):
        other.local_settings(capture)


def test_native_role_settings_rejects_stale_raw_transaction_ticket(native_module, role_db):
    owner = native_module.RoleSettings(1, str(role_db.db_path))
    try:
        assert owner.status()[0] == 0
        assert owner.apply((0, 0, "", None, (("active_llm_endpoint_id", None),)))[0] == 0
        outer = owner.apply((5, 0, "", None, ()))[3]
        inner = owner.apply((5, outer, "", None, ()))[3]
        assert outer and inner and outer != inner
        assert owner.apply((6, outer, "", None, ()))[0] == 4
        assert owner.apply((6, inner, "", None, ()))[0] == 0
        assert owner.apply((7, outer, "", None, ()))[0] == 0
        assert owner.apply((6, inner, "", None, ()))[0] == 4
    finally:
        owner.close()


def test_selected_role_effective_effort_uses_native_policy_with_legacy_parity(native_module, role_db, monkeypatch):
    from pal.llm import LLMRuntime
    source = RuntimeSettingRepository()
    endpoint = fixture_endpoint(LLMEndpointRepository(), "effort")
    source.set_active_llm_endpoint_id(endpoint.endpoint_id)
    source.set_think_level(endpoint.endpoint_id, "off")
    data = NativeRoleModelData(native_module, role_db.db_path)
    monkeypatch.setenv("PAL_BUNSHIN_NATIVE_MODEL_RPC", "1")
    portable = build_role_llm(llm_authority="manager_proxy", runtime_root=role_db.db_path.parent,
        run_id="portable-fixture", llm_repository=LLMEndpointRepository(), settings=source,
        config=RuntimeConfig.defaults())
    selected = build_role_llm(llm_authority="manager_proxy", runtime_root=role_db.db_path.parent,
        run_id="native-fixture", llm_repository=data.endpoint_repository, settings=data.settings_repository,
        config=RuntimeConfig.defaults(), role_model_capture=data.capture(), native_role_model=data)
    try:
        legacy = LLMRuntime._effective_thinking_level

        def forbidden(*args, **kwargs):
            pytest.fail("native role entered portable effort resolution")

        spec = selected.endpoint_resolver.endpoints[0]
        from pal.llm.compaction import native_origin
        assert selected.route_identity is data.route_identity
        assert selected.metadata().route_origin == native_origin(spec)
        for persisted in (" off ", "OFF", "\u00a0OFF\u3000", "unknown", ""):
            for persist in (False, True):
                for runtime in (portable, selected):
                    if persisted:
                        runtime.settings_repository.set(f"think_level:{endpoint.endpoint_id}", persisted)
                    else:
                        runtime.settings_repository.delete(f"think_level:{endpoint.endpoint_id}")
                with monkeypatch.context() as patch:
                    patch.setattr(selected.settings_repository, "get_think_level", forbidden)
                    patch.setattr(selected.settings_repository, "set_think_level", forbidden)
                    assert selected._effective_thinking_level(spec, persist=persist) == legacy(portable, spec, persist=persist)
                assert selected.settings_repository.get_think_level(endpoint.endpoint_id) == portable.settings_repository.get_think_level(endpoint.endpoint_id)
        with monkeypatch.context() as patch:
            patch.setattr(selected.settings_repository, "get_think_level", forbidden)
            patch.setattr(selected.settings_repository, "set_think_level", forbidden)
            assert selected.thinking_levels_snapshot() == {endpoint.endpoint_id: "off"}
        assert source.get_think_level(endpoint.endpoint_id) == "off"
        with pytest.raises(RuntimeError, match="cancel selection"):
            with selected.settings_repository.selection_transaction():
                selected.settings_repository.set_think_level(endpoint.endpoint_id, "unknown")
                assert selected._effective_thinking_level(spec) == "off"
                raise RuntimeError("cancel selection")
        assert selected.settings_repository.get_think_level(endpoint.endpoint_id) == "off"
    finally:
        selected.close()
        portable.close()


def test_role_effort_batch_ordered_refusal_and_exact_transaction(native_module, role_db, monkeypatch):
    from pal.llm.native_settings import NativeSettingsError, SettingsCode
    source = RuntimeSettingRepository()
    one = fixture_endpoint(LLMEndpointRepository(), "effort-one")
    two = fixture_endpoint(LLMEndpointRepository(), "effort-two")
    source.set_think_level(one.endpoint_id, "off")
    source.set_think_level(two.endpoint_id, "off")
    data = NativeRoleModelData(native_module, role_db.db_path)
    local = data.local_settings(data.capture())
    first = (one.endpoint_id, ("off", "high"), None, "high")
    invalid = (two.endpoint_id, ("off", "high"), ("off",), "off")
    try:
        local.set_think_level(one.endpoint_id, "unknown")
        assert local.resolve_model_effort_batch((first, invalid), persist=False) == ((0, "high", True), (1, None, False))
        assert local.get_think_level(one.endpoint_id) == "unknown"
        assert local.resolve_model_effort_batch((first, invalid, first), persist=True) == ((0, "high", True), (1, None, False))
        assert local.get_think_level(one.endpoint_id) == "high"
        assert local.get_think_level(two.endpoint_id) == "off"
        with pytest.raises(RuntimeError, match="cancel"):
            with local.selection_transaction():
                local.set_think_level(one.endpoint_id, "bad")
                assert local.resolve_model_effort_batch((first,), persist=True) == ((0, "high", True),)
                raise RuntimeError("cancel")
        assert local.get_think_level(one.endpoint_id) == "high"
        assert local.resolve_model_effort_batch((), persist=True) == ()
        assert source.get_think_level(one.endpoint_id) == "off"
    finally:
        local.close()
    with pytest.raises(NativeSettingsError) as closed:
        local.resolve_model_effort_batch((first,), persist=True)
    assert closed.value.status is SettingsCode.UNAVAILABLE
    monkeypatch.setattr(native_module, "ROLE_LOCAL_EFFORT_ENABLED", 0)
    with pytest.raises(RuntimeError, match="settings contract unavailable"):
        NativeRoleModelData(native_module, role_db.db_path)


def test_selected_role_usage_ledger_reuses_native_owner_without_portable_aggregate(native_module, role_db, monkeypatch):
    from pal.llm.attempts import LLMAttemptResult
    from pal.llm.ir import LLMUsageIR
    from pal.llm.native_usage import NativeUsageAccountingError, NativeUsageLedger, UsageCode
    from pal.llm.usage import LLMUsageLedger

    source = RuntimeSettingRepository()
    endpoint = fixture_endpoint(LLMEndpointRepository(), "usage-fixture")
    source.set_active_llm_endpoint_id(endpoint.endpoint_id)
    data = NativeRoleModelData(native_module, role_db.db_path)
    monkeypatch.setenv("PAL_BUNSHIN_NATIVE_MODEL_RPC", "1")
    legacy = LLMUsageLedger()

    def forbidden(*args, **kwargs):
        pytest.fail("selected role constructed an extra portable usage ledger")

    monkeypatch.setattr(LLMUsageLedger, "__init__", forbidden)
    # dataclass default_factory holds the original class; the actual selected
    # composition must supply its Native ledger before LLMRuntime constructs it.
    runtime = build_role_llm(llm_authority="manager_proxy", runtime_root=role_db.db_path.parent,
        run_id="private-fixture", llm_repository=data.endpoint_repository, settings=data.settings_repository,
        config=RuntimeConfig.defaults(), role_model_capture=data.capture(), native_role_model=data)
    ledger = runtime.usage_ledger
    assert isinstance(ledger, NativeUsageLedger)
    assert ledger.belongs_to(runtime.settings_repository)
    legacy.started_at = ledger.started_at
    identity = dict(endpoint_id=endpoint.endpoint_id, model_id=endpoint.model_id, provider=endpoint.provider)
    usage = LLMUsageIR(input_tokens=50, uncached_input_tokens=20, cached_input_tokens=30,
                       output_tokens=7, cost=.125, reported=True,
                       reported_fields=("input_tokens", "cached_input_tokens", "output_tokens", "cost"))
    attempt = LLMAttemptResult("physical-a", **identity, status="success", usage=usage)
    try:
        assert ledger.snapshot() == legacy.snapshot()
        for actor in (ledger, legacy):
            assert actor.record_attempt(attempt)
            assert not actor.record_attempt(attempt)
            actor.record_success(**identity, usage=usage, provider_response_count=1, usage_accounted=True)
            actor.record_failed_attempt(**identity)
            actor.record_failed_request(endpoint_id=endpoint.endpoint_id)
        assert ledger.snapshot() == legacy.snapshot()
        # Settings rollback does not roll back an independently observed
        # physical attempt, even though both domains use one FF lane.
        with pytest.raises(RuntimeError, match="rollback fixture"):
            with runtime.settings_repository.selection_transaction():
                runtime.settings_repository.set_think_level(endpoint.endpoint_id, "private")
                ledger.record_attempt(LLMAttemptResult("physical-b", **identity, status="success", usage=usage))
                raise RuntimeError("rollback fixture")
        legacy.record_attempt(LLMAttemptResult("physical-b", **identity, status="success", usage=usage))
        assert ledger.snapshot() == legacy.snapshot()
        assert runtime.settings_repository.get_think_level(endpoint.endpoint_id) == "off"
        before = ledger.snapshot()
        with pytest.raises(NativeUsageAccountingError) as refused:
            ledger.record_attempt(LLMAttemptResult("invalid", **identity, status="success", usage=LLMUsageIR(cost=float("nan"))))
        assert refused.value.status is UsageCode.INVALID
        assert ledger.snapshot() == before
    finally:
        runtime.close()
    with pytest.raises(NativeUsageAccountingError) as closed:
        ledger.snapshot()
    assert closed.value.status is UsageCode.UNAVAILABLE


def test_selected_role_requires_usage_ledger_contract_at_cold_bind(native_module, role_db, monkeypatch):
    monkeypatch.setattr(native_module, "ROLE_USAGE_LEDGER_ENABLED", 0)
    with pytest.raises(RuntimeError, match="native role local settings contract unavailable"):
        NativeRoleModelData(native_module, role_db.db_path)


def test_native_manager_model_observation_exact_and_coherent_with_live_settings(native_module, role_db):
    from pal.bunshin.native_role_model_data import NativeManagerModelData
    from threading import Event, Thread
    import sqlite3

    repository = LLMEndpointRepository()
    settings = RuntimeSettingRepository()
    first = fixture_endpoint(repository, "first")
    second = fixture_endpoint(repository, "second", enabled=False)
    settings.set_active_llm_endpoint_id(first.endpoint_id)
    data = NativeManagerModelData(native_module, role_db.db_path)
    observed, active, aliases = data.observe_endpoint(second.endpoint_id, include_aliases=False, read_active=True)
    assert observed == LLMEndpointSpec.from_value(second)
    assert active == first.endpoint_id and aliases == ()
    observed, active, aliases = data.observe_endpoint(first.endpoint_id, include_aliases=True, read_active=False)
    assert observed == LLMEndpointSpec.from_value(first)
    assert active is None
    assert aliases == tuple(LLMEndpointSpec.from_value(item) for item in repository.list_all())
    assert data.observe_endpoint("absent'endpoint", include_aliases=False, read_active=False) == (None, None, ())

    begun, stop = Event(), Event()
    errors = []
    ids = (first.endpoint_id, second.endpoint_id)

    def update():
        try:
            with sqlite3.connect(role_db.db_path, timeout=10) as db:
                begun.set()
                while not stop.is_set():
                    for identity in ids:
                        with db:
                            db.execute("UPDATE llm_endpoints SET enabled=(endpoint_id=?)", (identity,))
                            db.execute("UPDATE pal_runtime_settings SET setting_value=? WHERE setting_key='active_llm_endpoint_id'", (identity,))
                        if stop.is_set():
                            break
        except Exception as exc:
            errors.append(exc)
            begun.set()

    thread = Thread(target=update)
    thread.start()
    try:
        assert begun.wait(5)
        for _ in range(40):
            observed, active, aliases = data.observe_endpoint(first.endpoint_id, include_aliases=False, read_active=True)
            assert observed is not None
            assert observed.enabled == (active == first.endpoint_id)
            assert active in ids and aliases == ()
    finally:
        stop.set()
        thread.join(10)
    assert not thread.is_alive() and not errors


def test_native_manager_model_observation_version_required(native_module, role_db, monkeypatch):
    from pal.bunshin.native_role_model_data import NativeManagerModelData
    monkeypatch.setattr(native_module, "ROLE_MODEL_OBSERVE_ENABLED", 0)
    with pytest.raises(RuntimeError, match="native manager model observation contract unavailable"):
        NativeManagerModelData(native_module, role_db.db_path)


def test_native_local_model_view_matches_portable_lookup_budget_and_publication(native_module, role_db, monkeypatch):
    from pal.bunshin.llm_output_budget import BunshinEndpointResolver
    from pal.bunshin.native_role_endpoint_view import NativeRoleEndpointResolver

    repository = LLMEndpointRepository()
    text = fixture_endpoint(repository, "text", context_window=1000, max_output_tokens=500, supports_vision=False)
    vision = fixture_endpoint(repository, "vision", context_window=800, supports_vision=True)
    unbounded = fixture_endpoint(repository, "unbounded", context_window=None, max_output_tokens=None)
    data = NativeRoleModelData(native_module, role_db.db_path)
    capture = data.capture()
    for override in (None, 400, 2**100):
        portable = BunshinEndpointResolver(repository=data.endpoint_repository, initial_capture=capture.endpoints,
            max_output_tokens_override=override)
        selected = NativeRoleEndpointResolver(repository=data.endpoint_repository, initial_capture=capture.endpoints,
            max_output_tokens_override=override, view_factory=data.endpoint_view_factory, project_output=data.project_output)
        for identity in ("", "missing", text.endpoint_id, vision.endpoint_id, unbounded.endpoint_id):
            for requires_vision in (False, True):
                assert selected.lookup(identity, requires_vision=requires_vision) == portable.lookup(identity, requires_vision=requires_vision)
            assert selected.output_limit(identity) == portable.output_limit(identity)
            for requested in (None, 1, 500, 65536, 2**100):
                assert selected.output_budget(identity, requested, 2048) == portable.output_budget(identity, requested, 2048)
            for requested in (0, -1):
                with pytest.raises(ValueError, match="Requested output budget must be positive"):
                    selected.output_budget(identity, requested, 2048)
        before = selected.endpoints
        with pytest.raises(RuntimeError, match="catalogue view refused"):
            selected.publish((before[0], before[0]))
        assert selected.endpoints is before
        assert selected.output_limit(unbounded.endpoint_id) == portable.output_limit(unbounded.endpoint_id)
        # The selected native view never silently remounts following an
        # unowned assignment to the Python facade snapshot.
        selected.endpoints = tuple(reversed(before))
        with pytest.raises(RuntimeError, match="outside publication"):
            selected.lookup(text.endpoint_id)
        selected.publish(before)

    # Explicit refresh admits the whole replacement, including its role cap.
    selected = NativeRoleEndpointResolver(repository=data.endpoint_repository, initial_capture=capture.endpoints,
        max_output_tokens_override=400, view_factory=data.endpoint_view_factory, project_output=data.project_output)
    changed = LLMEndpointSpec.from_value(text).to_payload()
    repository.upsert(**{**changed, "enabled": False})
    new = fixture_endpoint(repository, "later", context_window=300)
    selected.refresh()
    assert selected.lookup(text.endpoint_id) is None
    assert selected.output_limit(new.endpoint_id) == 300
    assert selected.output_limit(vision.endpoint_id) == 400


def test_native_local_model_view_empty_capture_and_cold_contract(native_module, role_db, monkeypatch):
    from pal.bunshin.native_role_endpoint_view import NativeRoleEndpointResolver
    data = NativeRoleModelData(native_module, role_db.db_path)
    capture = data.capture()
    assert capture.endpoints == ()
    fixture_endpoint(LLMEndpointRepository(), "added-after-capture")
    selected = NativeRoleEndpointResolver(repository=data.endpoint_repository, initial_capture=capture.endpoints,
        view_factory=data.endpoint_view_factory, project_output=data.project_output)
    assert selected.endpoints == ()
    assert selected.output_budget("missing", None, 4096) == 4096
    selected.refresh()
    assert len(selected.endpoints) == 1
    monkeypatch.setattr(native_module, "ROLE_ENDPOINT_VIEW_ENABLED", 0)
    with pytest.raises(RuntimeError, match="native local model catalogue view unavailable"):
        NativeRoleModelData(native_module, role_db.db_path)


def test_role_output_projection_exact_portable_parity(native_module, role_db, monkeypatch):
    from pal.bunshin.llm_output_budget import with_role_output_budget
    from pal.bunshin.native_role_endpoint_view import NativeRoleOutputProjection

    data = NativeRoleModelData(native_module, role_db.db_path)
    original = LLMEndpointSpec.from_value(fixture_endpoint(LLMEndpointRepository(), "projection"))
    for capacity in (None, 800, 2**100 + 4, 2**20000):
        spec = LLMEndpointSpec.from_value({**original.to_payload(), "context_window": capacity,
                                          "max_output_tokens": 128})
        for requested in (None, 0, -1, True, False, " 360 ", "no", 5.9, 792, 800,
                          2**100 + 3, 2**100 + 5, 2**20001):
            expected = with_role_output_budget(spec, requested)
            actual = data.project_output(spec, requested)
            assert actual.to_payload() == expected.to_payload()
            assert spec.max_output_tokens == 128
    assert native_module.select_role_output_override(("a", "a")) == (0, 1)
    assert native_module.select_role_output_override(("01", "")) == (1, 0)
    assert native_module.select_role_output_override(("abcd", 1)) == (1, 0)
    with pytest.raises(RuntimeError, match="override unavailable"):
        NativeRoleOutputProjection(object())
    monkeypatch.setattr(native_module, "ROLE_OUTPUT_OVERRIDE_ENABLED", 0)
    with pytest.raises(RuntimeError, match="override unavailable"):
        NativeRoleModelData(native_module, role_db.db_path)


def test_selected_role_runtime_uses_native_local_model_view_for_selection_and_budget(native_module, role_db, monkeypatch):
    from pal.llm.runtime import EndpointResolver
    from pal.bunshin.native_role_endpoint_view import NativeRoleEndpointResolver

    source = RuntimeSettingRepository()
    endpoint = fixture_endpoint(LLMEndpointRepository(), "role-view", context_window=1000, max_output_tokens=500)
    source.set_active_llm_endpoint_id(endpoint.endpoint_id)
    data = NativeRoleModelData(native_module, role_db.db_path)
    monkeypatch.setenv("PAL_BUNSHIN_NATIVE_MODEL_RPC", "1")

    def forbidden(*args, **kwargs):
        pytest.fail("selected role entered portable endpoint lookup or output policy")

    monkeypatch.setattr("pal.bunshin.llm_output_budget._optional_positive_int", forbidden)
    from pal.bunshin.llm_output_budget import BunshinEndpointResolver
    monkeypatch.setattr(BunshinEndpointResolver, "__post_init__", forbidden)
    monkeypatch.setattr(BunshinEndpointResolver, "candidate", forbidden)
    for name in ("lookup", "output_limit", "output_budget"):
        monkeypatch.setattr(EndpointResolver, name, forbidden)
    runtime = build_role_llm(llm_authority="manager_proxy", runtime_root=role_db.db_path.parent,
        run_id="view-fixture", llm_repository=data.endpoint_repository, settings=data.settings_repository,
        config=RuntimeConfig.defaults(), role_model_capture=data.capture(), native_role_model=data, max_output_tokens_override=400)
    try:
        assert isinstance(runtime.endpoint_resolver, NativeRoleEndpointResolver)
        assert runtime.active_endpoint().endpoint_id == endpoint.endpoint_id
        assert runtime.resolve_max_output_tokens() == 400
        assert runtime.resolve_output_budget(requested=65536) == 400
        assert runtime.resolve_output_budget(preferred_endpoint_id=" ") == RuntimeConfig.defaults().fallback_max_output_tokens
        assert runtime.resolve_max_output_tokens(preferred_endpoint_id="missing") is None
        assert runtime._enabled_endpoints_for_preference(preferred_endpoint_id="missing") == []
        before = runtime.endpoint_resolver.endpoints
        current = LLMEndpointSpec.from_value(endpoint).to_payload()
        LLMEndpointRepository().upsert(**{**current, "base_url": "https://changed.invalid/v1"})
        with pytest.raises(ValueError, match="Replay-affecting endpoint changes"):
            runtime.refresh_llm_endpoints()
        assert runtime.endpoint_resolver.endpoints is before
        assert runtime.resolve_max_output_tokens() == 400
    finally:
        runtime.close()
