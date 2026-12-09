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
    monkeypatch.setattr(native_module, "PLUGIN_CLEANUP_ENABLED", 0)
    with pytest.raises(RuntimeError, match="cleanup contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_CLEANUP_ENABLED", 1)
    monkeypatch.setattr(native_module, "PLUGIN_MEMBERSHIP_ENABLED", 0)
    with pytest.raises(RuntimeError, match="membership contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_MEMBERSHIP_ENABLED", 1)
    monkeypatch.setattr(native_module, "PLUGIN_REGISTRATION_ENABLED", 0)
    with pytest.raises(RuntimeError, match="registration contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_REGISTRATION_ENABLED", 1)
    monkeypatch.setattr(native_module, "PLUGIN_GRAPH_ENABLED", 0)
    with pytest.raises(RuntimeError, match="contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_GRAPH_ENABLED", 1)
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


def test_plugin_dependency_graph_actual_portal_matches_portable_host(factory, tmp_path):
    import random
    from types import SimpleNamespace
    from pal.plugins.contracts import PluginManifest
    from pal.plugins.host import PluginHost

    db = setup_db(tmp_path)
    data = factory(db.db_path)
    # Exercise the actual legacy/Native Host decision methods on detached
    # declarations, without loading implementation payloads or tools.
    host = object.__new__(PluginHost)
    host.context = SimpleNamespace(port_registry={"port:a": object(), "port:c": object()})
    rng = random.Random(726)
    try:
        for _ in range(100):
            ids = ["p-a", "p-b", "p-茶", "p-z", "p-α"]
            rng.shuffle(ids)
            host.manifests = {}
            host.generations = {}
            host._pending_rollbacks = {}
            for i, name in enumerate(ids):
                deps = tuple(rng.sample(ids[:i] + ["missing"], rng.randrange(i + 2)))
                ports = tuple(rng.sample(["port:a", "port:b", "port:c", "missing"], rng.randrange(5)))
                host.manifests[name] = PluginManifest(name, "unresolved", "1",
                                                     requires_plugins=deps, requires_ports=ports)
                if rng.randrange(2):
                    host.generations[name] = object()
                elif rng.randrange(2):
                    host._pending_rollbacks[name] = object()
            def decisions():
                return (
                    host._topological_order(),
                    host._topological_order(attached_only=True),
                    [host._blocked_by(name) for name in ids + ["absent"]],
                    [host._dependents_of(name, transitive=transitive, attached_only=attached)
                     for name in ids + ["missing"] for transitive in (False, True) for attached in (False, True)],
                )
            host.native_data = None
            expected = decisions()
            host.native_data = data
            assert decisions() == expected

        host.manifests = {
            "a": PluginManifest("a", "unresolved", "1", requires_plugins=("b",)),
            "b": PluginManifest("b", "unresolved", "1", requires_plugins=("a",)),
            "c": PluginManifest("c", "unresolved", "1", requires_plugins=("b",)),
        }
        host.generations = {"c": object()}
        host._pending_rollbacks = {}
        with pytest.raises(ValueError, match="plugin dependency cycle at a"):
            host._topological_order()
        assert host._topological_order(attached_only=True) == ["c"]
        assert host._dependents_of("a", transitive=True, attached_only=True) == {"c"}
        with pytest.raises(RuntimeError, match="dependency graph refused"):
            data.graph((0, "", False, False, (("a", (), (), False), ("a", (), (), False)), ()))
        for malformed in ((0, "", False, False, [], ()),
                          (3, "", False, False, (), ()),
                          (0, "", False, False, (("a", (), (), 1),), ())):
            with pytest.raises(TypeError, match="argument conversion failed"):
                data._owner.graph(malformed)

    finally:
        data.close()
        db.close()


def test_plugin_dependency_plan_drives_actual_local_lifecycle(factory, tmp_path, monkeypatch):
    import sys
    from pal.plugins.host import PluginHost
    from pal.shared import RuntimeStatus
    from tests.core_factory import build_core
    from tests.test_plugin_raii import _write_plugin

    root = tmp_path / "builtin"
    _write_plugin(root, "fixture_base")
    _write_plugin(root, "fixture_leaf", requires=("fixture_base",))
    db = setup_db(tmp_path)
    data = factory(db.db_path)
    ledger = []
    host = PluginHost(context=build_core().context, runtime_root=tmp_path, builtin_root=root,
                      services={"ledger": ledger}, native_data=data)
    calls = []
    plan = data.graph
    def observed(query):
        calls.append(query[0])
        return plan(query)
    monkeypatch.setattr(data, "graph", observed)
    sys.path.insert(0, str(root))
    try:
        host.bootstrap()
        assert [entry[:2] for entry in ledger] == [("fixture_base", "start"), ("fixture_leaf", "start")]
        from pal.core.registration_state import RegistrationPhase
        from pal.plugins.native_data import NativeRegistrationState
        scopes = [item.scope for item in host.generations.values()]
        assert all(isinstance(scope.registration, NativeRegistrationState) and
                   scope.registration.phase is RegistrationPhase.ACTIVE for scope in scopes)
        assert host.detach("fixture_base")["status"] == RuntimeStatus.OK
        assert all(scope.registration.phase is RegistrationPhase.CLOSED for scope in scopes)
        assert [entry[:2] for entry in ledger][-2:] == [("fixture_leaf", "cleanup"), ("fixture_base", "cleanup")]
        assert host.attach("fixture_base")["status"] == RuntimeStatus.OK
        assert [entry[:2] for entry in ledger][-2:] == [("fixture_base", "start"), ("fixture_leaf", "start")]
        assert set(calls) == {0, 1, 2}
    finally:
        host.shutdown()
        sys.path.remove(str(root))
        data.close()
        db.close()


def test_native_registration_matches_every_legacy_transition(factory, native_module, tmp_path):
    from itertools import product
    from pal.core.registration_state import RegistrationEvent as E, RegistrationPhase as S, RegistrationState
    from pal.plugins.native_data import NativeRegistrationState

    db = setup_db(tmp_path)
    data = factory(db.db_path)
    paths = {
        S.PREPARING: (),
        S.REGISTERED: ((E.CLAIM, True),),
        S.PUBLISHING: ((E.CLAIM, True), (E.PUBLISH, True)),
        S.ACTIVE: ((E.CLAIM, True), (E.PUBLISH, True), (E.COMMIT, True)),
        S.WITHDRAWING: ((E.RETIRE, True),),
        S.CLEANING: ((E.ABANDON, False),),
        S.CLOSED: ((E.ABANDON, False), (E.CLOSE, False)),
    }
    def native_at(phase):
        owner = data.registration()
        for event, owns in paths[phase]:
            owner.advance(event, owns_registration=owns)
        assert owner.phase is phase
        return owner

    def observe(owner, event, owns):
        try:
            if event is None:
                owner.begin_retirement(owns_registration=owns)
            else:
                owner.advance(event, owns_registration=owns)
        except ValueError as error:
            diagnostic = str(error)
        else:
            diagnostic = None
        return owner.phase, owner.publishing, diagnostic

    try:
        for phase, owns, event in product(S, (False, True), (*E, None)):
            assert observe(native_at(phase), event, owns) == observe(RegistrationState(phase), event, owns)
        with pytest.raises(RuntimeError, match="registration refused"):
            NativeRegistrationState(native_module.PluginRegistration(0))
        raw = native_module.PluginRegistration(1)
        with pytest.raises(TypeError, match="argument conversion failed"):
            raw.advance((8, True))
        with pytest.raises(TypeError, match="argument conversion failed"):
            raw.advance((0, 1))
    finally:
        data.close()
        db.close()


def test_native_membership_exact_receipt_and_cleanup_debt(native_module, caplog):
    from types import SimpleNamespace
    from pal.core.registration_state import RegistrationEvent as E, RegistrationPhase as S, RegistrationState
    from pal.core.module_registry import ModuleHandle, MODULE_TIER_DETACHABLE
    from pal.plugins.native_membership import NativePluginMembership

    raw = native_module.PluginMembership(1)
    real = raw
    class LostReceipt:
        lose_claim = True
        lose_release = True
        def read(self):
            return real.read()
        def lookup(self, identity):
            return real.lookup(identity)
        def claim(self, command):
            result = real.claim(command)
            if self.lose_claim:
                self.lose_claim = False
                raise RuntimeError("fixture lost claim receipt")
            return result
        def release(self, command):
            result = real.release(command)
            if self.lose_release and result[0] == 0:
                self.lose_release = False
                raise RuntimeError("fixture lost release receipt")
            return result

    roster = NativePluginMembership(LostReceipt(), native_module.PluginCleanup)
    def closed_scope():
        return SimpleNamespace(registration=RegistrationState(S.CLOSED))
    first_scope = SimpleNamespace(registration=RegistrationState(S.PUBLISHING))
    first = roster.bind_generation("a", object(), first_scope, ModuleHandle("a", MODULE_TIER_DETACHABLE))
    assert first.number == 1 and roster.generations["a"] is first
    with pytest.raises(RuntimeError, match="code=6"):
        roster.release_generation("a", first)
    assert roster.generations["a"] is first
    with pytest.raises(RuntimeError, match="code=2"):
        roster.retain_rollback("a", (None, object()))
    first_scope.registration.begin_retirement(owns_registration=False)
    first_scope.registration.advance(E.CLOSE, owns_registration=False)
    roster.release_generation("a", first)
    assert first.cleanup.released and not first.cleanup_started
    assert not roster.generations and "Recovered exact native plugin membership" in caplog.text
    rollback = (closed_scope(), object())
    roster.retain_rollback("b", rollback)
    second = roster.bind_generation("a", object(), closed_scope(), ModuleHandle("a", MODULE_TIER_DETACHABLE))
    assert second.number == 2 and tuple(roster.generations) == ("a",)
    assert roster.rollbacks["b"] is rollback
    with pytest.raises(RuntimeError, match="exact payload"):
        roster.release_generation("a", first)
    assert roster.generations["a"] is second
    with pytest.raises(RuntimeError, match="code=2"):
        first.begin_cleanup()
    assert not second.cleanup_started and not second.cleanup.released
    second.begin_cleanup()
    second.retain_cleanup_failure(("original failure",))
    second.retain_cleanup_failure(("retry failure",))
    assert second.cleanup_started and second.cleanup_errors == ("retry failure",)
    roster.release_rollback("b", rollback)
    roster.release_generation("a", second)
    assert second.cleanup.released and second.cleanup_started and second.cleanup_errors == ("retry failure",)
    assert raw.read() == (0, ()) and not roster._payloads
    with pytest.raises(RuntimeError, match="initial receipt mismatch"):
        NativePluginMembership(native_module.PluginMembership(0), native_module.PluginCleanup)
    # The adapter's projection is a borrowed view, not a reference cycle
    # that prolongs the lifetime of the native membership owner.
    from weakref import ref
    view = roster.generations
    borrowed = ref(roster)
    del roster
    assert borrowed() is None
    with pytest.raises(RuntimeError, match="owner retired"):
        list(view)



def test_native_membership_raw_order_and_stale_ticket(native_module):
    owner = native_module.PluginMembership(1)
    a = owner.claim(("a", 1, 1))
    assert a == (0, 1, 1, 1, 1)
    assert owner.claim(("a", 2, 2)) == (2, 1, 1, 1, 1)
    assert owner.claim(("b", 2, 2)) == (0, 2, 2, 0, 2)
    assert owner.claim(("c", 1, 3)) == (0, 1, 3, 2, 3)
    assert owner.release(("a", 1, 1, False)) == (6, 1, 1, 1, 1)
    assert owner.release(("a", 1, 1, True)) == a
    assert owner.claim(("a", 1, 4)) == (0, 1, 4, 3, 4)
    assert owner.release(("a", 1, 1, True)) == (3, 1, 4, 3, 4)
    assert owner.read() == (0, (("b", 2, 2, 0, 2), ("c", 1, 3, 2, 3), ("a", 1, 4, 3, 4)))
    with pytest.raises(TypeError, match="argument conversion failed"):
        owner.release(("a", 1, 4, 1))


def test_native_membership_unconfirmed_claim_keeps_opaque_binding(native_module):
    from pal.plugins.native_membership import NativePluginMembership
    from pal.core.registration_state import RegistrationState
    from pal.core.module_registry import ModuleHandle, MODULE_TIER_DETACHABLE
    from types import SimpleNamespace

    real = native_module.PluginMembership(1)

    class Lost:
        def read(self):
            return real.read()
        def lookup(self, identity):
            raise RuntimeError("fixture receipt unavailable")
        def claim(self, value):
            assert real.claim(value)[0] == 0
            raise RuntimeError("fixture claim receipt lost")
        def release(self, value):
            raise AssertionError("must not blindly release")

    roster = NativePluginMembership(Lost(), native_module.PluginCleanup)
    scope = SimpleNamespace(registration=RegistrationState())
    with pytest.raises(RuntimeError, match="claim receipt lost"):
        roster.bind_generation("x", object(), scope, ModuleHandle("x", MODULE_TIER_DETACHABLE))
    assert len(roster._payloads) == 1 and real.lookup("x")[1] == 1
    with pytest.raises(RuntimeError, match="remains unconfirmed"):
        list(roster.generations)


def test_native_cleanup_owner_preserves_terminal_evidence(native_module, caplog):
    from pal.plugins.native_cleanup import NativeGenerationCleanup
    from pal.plugins.lifecycle import PortableGenerationCleanup

    def calls(owner, sequence):
        observations = []
        for action, args in sequence:
            try:
                getattr(owner, action)(*args)
            except (RuntimeError, ValueError):
                refused = True
            else:
                refused = False
            observations.append((refused, owner.started, owner.released, owner.errors))
        return observations

    sequences = (
        (("release", ()), ("begin", ()), ("fail", (("late",),))),
        (("begin", ()), ("begin", ()), ("fail", (("first", "second"),)),
         ("fail", (("retry",),)), ("release", ()), ("release", ())),
        (("fail", ((),)), ("fail", (("rollback",),)), ("release", ())),
    )
    for sequence in sequences:
        native_owner = NativeGenerationCleanup(native_module.PluginCleanup(1))
        assert calls(native_owner, sequence) == calls(PortableGenerationCleanup(), sequence)

    raw = native_module.PluginCleanup(1)
    assert raw.apply((2, (), False))[0] == 1
    assert raw.observe() == (0, 0, False, False, ())
    with pytest.raises(TypeError, match="argument conversion failed"):
        raw.apply((1, ["error"], False))
    with pytest.raises(RuntimeError, match="cleanup refused"):
        NativeGenerationCleanup(native_module.PluginCleanup(0))

    class Lost:
        def observe(self):
            return raw.observe()
        def apply(self, command):
            result = raw.apply(command)
            assert result[0] == 0
            raise RuntimeError("fixture lost cleanup phase receipt")

    owner = NativeGenerationCleanup(Lost())
    owner.fail(("failure",))
    owner.release()
    assert owner.started and owner.released and owner.errors == ("failure",)
    assert "Recovered exact native plugin cleanup receipt" in caplog.text
