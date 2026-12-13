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
    monkeypatch.setattr(native_module, "PLUGIN_PUBLICATION_ENABLED", 0)
    with pytest.raises(RuntimeError, match="plugin publication contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_PUBLICATION_ENABLED", 1)
    monkeypatch.setattr(native_module, "PLUGIN_SCOPE_ROLLBACK_ENABLED", 0)
    with pytest.raises(RuntimeError, match="scope rollback contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_SCOPE_ROLLBACK_ENABLED", 1)
    monkeypatch.setattr(native_module, "PLUGIN_SCOPE_CLEANUP_ENABLED", 0)
    with pytest.raises(RuntimeError, match="scope cleanup contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_SCOPE_CLEANUP_ENABLED", 1)
    monkeypatch.setattr(native_module, "PLUGIN_RETIREMENT_ENABLED", 0)
    with pytest.raises(RuntimeError, match="retirement contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_RETIREMENT_ENABLED", 1)
    monkeypatch.setattr(native_module, "PLUGIN_MANAGEMENT_ENABLED", 0)
    with pytest.raises(RuntimeError, match="management contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_MANAGEMENT_ENABLED", 1)
    monkeypatch.setattr(native_module, "PLUGIN_BATCH_ENABLED", 0)
    with pytest.raises(RuntimeError, match="batch contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_BATCH_ENABLED", 1)
    monkeypatch.setattr(native_module, "PLUGIN_ATTACH_ENABLED", 0)
    with pytest.raises(RuntimeError, match="attach contract unavailable"):
        NativePluginDataFactory(native_module)
    monkeypatch.setattr(native_module, "PLUGIN_ATTACH_ENABLED", 1)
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
        from pal.plugins.native_scope_cleanup import NativeScopeCleanup
        assert all(isinstance(scope.cleanup_stack, NativeScopeCleanup) and scope.cleanups is scope.cleanup_stack for scope in scopes)
        assert all(isinstance(scope.registration, NativeRegistrationState) and
                   scope.registration.phase is RegistrationPhase.ACTIVE for scope in scopes)
        assert host.detach("fixture_base")["status"] == RuntimeStatus.OK
        assert all(scope.registration.phase is RegistrationPhase.CLOSED for scope in scopes)
        assert [entry[:2] for entry in ledger][-2:] == [("fixture_leaf", "cleanup"), ("fixture_base", "cleanup")]
        assert host.attach("fixture_base")["status"] == RuntimeStatus.OK
        assert [entry[:2] for entry in ledger][-2:] == [("fixture_base", "start"), ("fixture_leaf", "start")]
        assert set(calls) == {0, 1, 2}
        assert host._attachment is not None and host._attachment._owner.active() == 0
        assert host._attaching == set()
        assert host._batch is not None and host._batch._owner.active() == 0
        assert host._management is not None and host._management.active() == 0
        assert host._retirement is not None and host._retirement.active() == 0
        assert host._scope_rollback is not None and host._scope_rollback.active() == 0
        assert host._publication is not None and host._publication.active() == 0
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

def test_native_attach_exact_continuation_and_lost_receipts(native_module, caplog):
    from pal.plugins.native_attach import AttachAction as A, AttachUpdate, NativeAttachCoordinator, callback_receipt
    from pal.shared import RuntimeStatus

    owner = native_module.PluginAttach(1)

    class LostReceipts:
        def __init__(self):
            self.lost_begin = self.lost_settle = self.lost_close = True

        def active(self):
            return owner.active()

        def begin(self, value):
            result = owner.begin(value)
            if self.lost_begin:
                self.lost_begin = False
                raise RuntimeError("fixture lost begin")
            return result

        def settle(self, value):
            result = owner.settle(value)
            if self.lost_settle:
                self.lost_settle = False
                raise RuntimeError("fixture lost settle")
            return result

        def close(self, value):
            result = owner.close(value)
            if self.lost_close:
                self.lost_close = False
                raise RuntimeError("fixture lost close")
            return result

        def lookup(self, value):
            return owner.lookup(value)

        def observe(self, value):
            return owner.observe(value)

    coordinator = NativeAttachCoordinator(LostReceipts())
    with coordinator.attempt("parent", False, False, True, ("dep",)) as step:
        assert step.target == "dep" and step.action is A.PROBE_DEPENDENCY
        ticket = step.ticket
        with coordinator.attempt("parent", False, False, True, ()) as duplicate:
            assert duplicate.ticket == 0 and duplicate.action is A.DONE
            assert duplicate.status is RuntimeStatus.ERROR and duplicate.update is AttachUpdate.LOAD_FAILED
            assert duplicate.diagnostic == "plugin dependency cycle at parent"
        assert owner.active() == 1
        step = coordinator.settle(step, (True, True, False, False))
        assert step.action is A.ATTACH_DEPENDENCY
        assert owner.settle((ticket, step.sequence - 1, int(A.PROBE_DEPENDENCY), "dep", (True, True, True, False)))[0] == 2
        step = coordinator.settle(step, callback_receipt(RuntimeStatus.OK))
        assert step.action is A.BLOCKERS
        step = coordinator.settle(step, ())
        step = coordinator.settle(step, callback_receipt(RuntimeStatus.OK))
        step = coordinator.settle(step, ("restored",))
        step = coordinator.settle(step, (True, True))
        step = coordinator.settle(step, True)
        step = coordinator.settle(step, callback_receipt(RuntimeStatus.ERROR, "fixture"))
        assert step.action is A.DONE and step.update is AttachUpdate.ATTACHED
        assert step.status is RuntimeStatus.ERROR and step.diagnostic == "Dependent restoration failed:\nrestored: fixture"
        assert owner.active() == 1
    assert owner.active() == 0 and owner.observe(ticket)[0] == 2
    assert "admission receipt" in caplog.text and "continuation receipt" in caplog.text and "close receipt" in caplog.text
    with pytest.raises(ValueError, match="effect failed"):
        with coordinator.attempt("parent", False, False, True, ()) as step:
            assert step.ticket != ticket
            raise ValueError("effect failed")
    assert owner.active() == 0
    with coordinator.attempt("missing", False, False, False, ()) as step:
        assert step.status is RuntimeStatus.NOT_FOUND and not step.ticket


def test_native_attach_raw_wrong_payload_and_receipt(native_module):
    owner = native_module.PluginAttach(1)
    assert native_module.PluginAttach(0).begin((1, "p", False, False, True, ()))[0] == 4
    initial = owner.begin((1, "p", False, False, True, ("d",)))
    _, ticket, sequence, action, target, *_ = initial
    assert owner.begin((1, "another", False, False, True, ()))[0] == 1
    assert owner.settle((ticket, sequence, action, "different", (True, True, True, False)))[0] == 2
    with pytest.raises(TypeError, match="argument conversion failed"):
        owner.settle((ticket, sequence, action, target, True))
    assert owner.observe(ticket) == initial
    assert owner.close(ticket) == 0 and owner.close(ticket) == 2
    newer = owner.begin((2, "p", False, False, True, ()))
    assert newer[1] != ticket and owner.observe(ticket)[0] == 2
    assert owner.close(newer[1]) == 0


def test_native_attach_dependency_refusals_match_portable(factory, tmp_path):
    from pal.plugins.host import PluginHost
    from pal.shared import RuntimeStatus
    from tests.core_factory import build_core
    from tests.test_plugin_raii import _write_plugin

    outcomes = []
    for native in (False, True):
        runtime = tmp_path / str(native)
        root = runtime / "builtin"
        _write_plugin(root, "cycle_a", requires=("cycle_b",))
        _write_plugin(root, "cycle_b", requires=("cycle_a",))
        _write_plugin(root, "disabled", enabled=False)
        _write_plugin(root, "needs_disabled", requires=("disabled",))
        _write_plugin(root, "needs_missing", requires=("unknown",))
        db = setup_db(runtime)
        data = factory(db.db_path) if native else None
        ledger = []
        host = PluginHost(context=build_core().context, runtime_root=runtime, builtin_root=root,
                          services={"ledger": ledger}, native_data=data)
        try:
            host.rescan()
            statuses = [host._attach_with_dependencies(name)
                        for name in ("cycle_a", "needs_disabled", "needs_missing", "unknown")]
            assert statuses == [RuntimeStatus.ERROR] * 3 + [RuntimeStatus.NOT_FOUND]
            assert not ledger and not host.generations and not host._attaching
            if native:
                assert host._attachment is not None and host._attachment._owner.active() == 0
            outcomes.append((statuses, [(name, host._record(name).last_error)
                                        for name in ("cycle_a", "cycle_b", "needs_disabled", "needs_missing")]))
        finally:
            host.shutdown()
            if data is not None:
                data.close()
            db.close()
    assert outcomes[0] == outcomes[1]


def test_native_attach_recovers_malformed_admission_and_refuses_unknown(native_module):
    from pal.plugins.native_attach import NativeAttachCoordinator
    owner = native_module.PluginAttach(1)

    class MalformedAdmission:
        def __init__(self):
            self.fail_observation = False

        def begin(self, value):
            owner.begin(value)
            return (0, 0, 0, 0, "", 0, 0, "")

        def lookup(self, value):
            if self.fail_observation:
                raise RuntimeError("observation unavailable")
            return owner.lookup(value)

        def active(self):
            return owner.active()

        def close(self, value):
            return owner.close(value)

    adapter = MalformedAdmission()
    coordinator = NativeAttachCoordinator(adapter)
    with coordinator.attempt("first", False, False, True, ()) as step:
        assert step.ticket and owner.active() == 1
    assert owner.active() == 0
    adapter.fail_observation = True
    with pytest.raises(RuntimeError, match="terminal receipt mismatch"):
        with coordinator.attempt("second", False, False, True, ()):
            pytest.fail("unconfirmed ownership admitted")
    assert owner.active() == 1
    with pytest.raises(RuntimeError, match="admission remains unconfirmed"):
        with coordinator.attempt("other", False, False, True, ()):
            pytest.fail("new attempt admitted while ownership unknown")
    assert owner.close(owner.lookup(2)[1]) == 0

def test_native_batch_exact_order_and_receipt_recovery(native_module, caplog):
    from pal.plugins.native_batch import BatchAction as A, BatchMode as M, NativeBatchCoordinator, callback_receipt
    from pal.shared import RuntimeStatus as S

    raw_owner = native_module.PluginBatch(1)
    nodes = (("root", (), (), True), ("child", ("root",), (), True), ("leaf", ("child",), (), True))

    class LostReceipts:
        def __init__(self):
            self.first = [True, True, True]

        def active(self):
            return raw_owner.active()

        def lookup(self, value):
            return raw_owner.lookup(value)

        def observe(self, value):
            return raw_owner.observe(value)

        def begin(self, value):
            receipt = raw_owner.begin(value)
            if self.first[0]:
                self.first[0] = False
                raise RuntimeError("fixture missing admission")
            return receipt

        def settle(self, value):
            receipt = raw_owner.settle(value)
            if self.first[1]:
                self.first[1] = False
                raise RuntimeError("fixture missing continuation")
            return receipt

        def close(self, value):
            receipt = raw_owner.close(value)
            if self.first[2]:
                self.first[2] = False
                raise RuntimeError("fixture missing close")
            return receipt

    coordinator = NativeBatchCoordinator(LostReceipts())
    with coordinator.attempt(M.DETACH, "root", True, nodes) as step:
        assert step.action is A.SUSPEND and step.target == "leaf"
        stale = step
        step = coordinator.settle(step, None)
        assert step.action is A.DETACH and step.target == "leaf"
        assert raw_owner.settle((stale.ticket, stale.sequence, int(stale.action), stale.target, None))[0] == 2
        step = coordinator.settle(step, callback_receipt(S.OK))
        assert step.action is A.SUSPEND and step.target == "child"
        step = coordinator.settle(step, None)
        step = coordinator.settle(step, callback_receipt(S.ERROR, "cleanup incomplete"))
        assert step.action is A.DONE and step.blocked_by == "child" and step.status is S.ERROR
        assert step.diagnostic == "cleanup incomplete"
    assert raw_owner.active() == 0
    assert all(f"native plugin lifecycle batch {name} receipt" in caplog.text for name in ("admission", "continuation", "close"))
    with coordinator.attempt(M.SHUTDOWN, "", True, ()) as step:
        assert step.action is A.VERIFY_EMPTY
        step = coordinator.settle(step, False)
        assert step.action is A.DONE and step.status is S.ERROR
    with coordinator.attempt(M.STARTUP, "", True, nodes) as step:
        for target in ("root", "child", "leaf"):
            assert step.action is A.PROBE_ENABLED and step.target == target
            step = coordinator.settle(step, True)
            assert step.action is A.ATTACH and step.target == target
            step = coordinator.settle(step, callback_receipt(S.ERROR))
        assert step.action is A.DONE and step.status is S.OK
    assert raw_owner.active() == 0


def test_native_batch_refuses_wrong_receipts_and_cycles(native_module):
    from pal.plugins.native_batch import BatchMode as M, NativeBatchCoordinator
    raw = native_module.PluginBatch(1)
    assert native_module.PluginBatch(0).begin((1, 0, "", True, ()))[0] == 4
    nodes = (("b", ("a",), (), True), ("a", ("b",), (), True))
    coordinator = NativeBatchCoordinator(raw)
    from pal.shared import RuntimeStatus
    with coordinator.attempt(M.DETACH, "", False, nodes) as missing:
        assert missing.status is RuntimeStatus.NOT_FOUND and not missing.ticket
    with pytest.raises(ValueError, match="plugin dependency cycle"):
        with coordinator.attempt(M.SHUTDOWN, "", True, nodes):
            pytest.fail("cyclic shutdown admitted")
    with coordinator.attempt(M.STARTUP, "", True, nodes) as step:
        assert step.target == "a"
        with pytest.raises(TypeError, match="argument conversion failed"):
            raw.settle((step.ticket, step.sequence, int(step.action), step.target, None))
        assert raw.settle((step.ticket, step.sequence, int(step.action), "b", False))[0] == 2
        step = coordinator.settle(step, False)
        assert step.target == "b"
    assert raw.active() == 0


def test_native_batch_matches_actual_portable_cleanup_hold_and_retry(factory, tmp_path):
    import sys
    from pal.plugins.host import PluginHost
    from pal.shared import RuntimeStatus
    from tests.core_factory import build_core
    from tests.test_plugin_raii import _write_plugin

    outcomes = []
    for native in (False, True):
        runtime = tmp_path / str(native)
        root = runtime / "builtin"
        _write_plugin(root, "batch_fixture_a")
        _write_plugin(root, "batch_fixture_b", requires=("batch_fixture_a",))
        _write_plugin(root, "batch_fixture_c", requires=("missing_dependency",))
        _write_plugin(root, "batch_fixture_d")
        db = setup_db(runtime)
        data = factory(db.db_path) if native else None
        ledger = []
        host = PluginHost(context=build_core().context, runtime_root=runtime, builtin_root=root,
                          services={"ledger": ledger}, native_data=data)
        refuse = True

        def cleanup():
            if refuse:
                raise RuntimeError("private fixture cleanup hold")

        sys.path.insert(0, str(root))
        try:
            host.bootstrap()
            assert set(host.generations) == {"batch_fixture_a", "batch_fixture_b", "batch_fixture_d"}
            assert host._record("batch_fixture_c").last_error == "dependency disabled or missing: missing_dependency"
            base = host.generations["batch_fixture_a"]
            child = host.generations["batch_fixture_b"]
            child.scope.defer(cleanup)
            denied = host.detach("batch_fixture_a")
            assert denied["status"] == RuntimeStatus.ERROR and denied["blocked_by"] == "batch_fixture_b"
            assert host.generations["batch_fixture_a"] is base
            assert host.generations["batch_fixture_b"] is child and child.cleanup_started
            assert not base.cleanup_started
            host.shutdown()
            assert host.shutdown_errors and "batch_fixture_b" in host.shutdown_errors[0]
            assert host.generations["batch_fixture_a"] is base and not base.cleanup_started
            assert set(host.generations) == {"batch_fixture_a", "batch_fixture_b"}
            refuse = False
            host.shutdown()
            assert not host.shutdown_errors and not host.generations
            if native:
                assert host._batch is not None and host._batch._owner.active() == 0
            outcomes.append([entry[:2] for entry in ledger])
        finally:
            refuse = False
            host.shutdown()
            sys.path.remove(str(root))
            if data is not None:
                data.close()
            db.close()
    assert outcomes[0] == outcomes[1]


def test_native_management_exact_receipts_and_unknown_preference(native_module, caplog):
    from pal.plugins.native_management import ManagementMode as M, ManagementAction as A, ManagementResult as R, NativeManagementCoordinator
    from pal.plugins.native_batch import callback_receipt
    from pal.shared import RuntimeStatus as S
    owner = native_module.PluginManagement(1)

    class LostStage:
        def __init__(self):
            self.lost = True

        def active(self):
            return owner.active()

        def begin(self, value):
            return owner.begin(value)

        def lookup(self, value):
            return owner.lookup(value)

        def observe(self, value):
            return owner.observe(value)

        def close(self, value):
            return owner.close(value)

        def settle(self, value):
            receipt = owner.settle(value)
            if self.lost:
                self.lost = False
                raise RuntimeError("fixture lost preference receipt")
            return receipt

    coordinator = NativeManagementCoordinator(LostStage())
    facts = (1, False, False, False, False, False, True)
    with coordinator.attempt(M.ENABLE, "local", facts) as step:
        assert step.action is A.STAGE_ENABLE
        stale = step
        step = coordinator.settle(step, True)
        assert step.action is A.ATTACH
        assert owner.settle((stale.ticket, stale.sequence, int(stale.action), stale.target, True))[0] == 2
        step = coordinator.settle(step, callback_receipt(S.ERROR))
        assert step.action is A.RESTORE_ENABLE and not step.previous_enabled and step.previously_disabled
        step = coordinator.settle(step, True)
        assert step.action is A.DONE and step.result is R.OPERATION and step.status is S.ERROR
    assert owner.active() == 0 and "native plugin management continuation receipt" in caplog.text
    with pytest.raises(ValueError, match="write extent unknown") as raised:
        with coordinator.attempt(M.ENABLE, "local", facts) as step:
            ticket = step.ticket
            raise ValueError("write extent unknown")
    assert owner.active() == 1 and "close refused" in str(raised.value.__notes__)
    with pytest.raises(RuntimeError, match="admission remains unconfirmed"):
        with coordinator.attempt(M.ATTACH, "other", facts):
            pytest.fail("unconfirmed preference owner admitted another operation")
    # Reconcile the exact fixture mutation without replaying a real write.
    raw = owner.observe(ticket)
    assert raw[3] == int(A.STAGE_ENABLE)
    result = owner.settle((ticket, raw[2], raw[3], raw[4], False))
    assert result[3] == int(A.DONE) and owner.close(ticket) == 0
    assert native_module.PluginManagement(0).begin((1, int(M.ENABLE), "local", facts))[0] == 4


def test_native_management_matches_actual_portable_preferences(factory, tmp_path, monkeypatch):
    import sys
    from pal.plugins.host import PluginHost
    from pal.shared import RuntimeStatus
    from tests.core_factory import build_core
    from tests.test_plugin_raii import _write_plugin

    outcomes = []
    for native in (False, True):
        runtime = tmp_path / str(native)
        root = runtime / "builtin"
        _write_plugin(root, "manage_fixture_base", enabled=False)
        _write_plugin(root, "manage_fixture_child", requires=("manage_fixture_base",), enabled=False)
        db = setup_db(runtime)
        data = factory(db.db_path) if native else None
        ledger = []
        host = PluginHost(context=build_core().context, runtime_root=runtime, builtin_root=root,
                          services={"ledger": ledger}, native_data=data)
        sys.path.insert(0, str(root))
        base, child = "manage_fixture_base", "manage_fixture_child"
        try:
            host.bootstrap()
            assert not host.generations
            denied = host.attach(child)
            assert denied["status"] == RuntimeStatus.FORBIDDEN
            assert host.disable(child)["status"] == RuntimeStatus.OK
            failed = host.enable(child)
            assert failed["status"] == RuntimeStatus.ERROR and not host._record(child).enabled
            assert child in host.first_party_disabled and host.settings.get("plugin.enabled:" + child) is False
            original = host._attach_with_dependencies
            def refused(_plugin):
                raise ValueError("private fixture failed attachment")
            with monkeypatch.context() as patch:
                patch.setattr(host, "_attach_with_dependencies", refused)
                with pytest.raises(ValueError, match="private fixture failed attachment"):
                    host.enable(child)
            assert host._attach_with_dependencies == original
            assert not host._record(child).enabled and child in host.first_party_disabled
            assert host.enable(base)["status"] == RuntimeStatus.OK
            assert host.enable(child)["status"] == RuntimeStatus.OK
            previous = host.generations[child]
            assert host.attach(child)["status"] == RuntimeStatus.OK and host.generations[child] is previous
            assert host.reattach(child)["status"] == RuntimeStatus.OK and host.generations[child] is not previous
            assert host.disable(base)["status"] == RuntimeStatus.OK and not host.generations
            assert host._record(child).enabled and not host._record(base).enabled
            assert host.enable(base)["status"] == RuntimeStatus.OK and set(host.generations) == {base, child}
            if native:
                assert host._management is not None and host._management.active() == 0
            outcomes.append((denied, failed, [entry[:2] for entry in ledger]))
        finally:
            host.shutdown()
            sys.path.remove(str(root))
            if data is not None:
                data.close()
            db.close()
    assert outcomes[0] == outcomes[1]


def test_native_retirement_preserves_exact_member_and_failure_receipts(native_module, caplog):
    from pal.plugins.native_retirement import RetirementAction as A, Member as M, Result, NativeRetirementCoordinator
    from pal.plugins.native_batch import callback_receipt
    from pal.shared import RuntimeStatus as S
    raw = native_module.PluginRetirement(1)

    class MissingReceipt:
        def __init__(self):
            self.missing = True

        def active(self):
            return raw.active()

        def begin(self, value):
            return raw.begin(value)

        def lookup(self, value):
            return raw.lookup(value)

        def observe(self, value):
            return raw.observe(value)

        def close(self, value):
            return raw.close(value)

        def settle(self, value):
            result = raw.settle(value)
            if self.missing:
                self.missing = False
                raise RuntimeError("fixture lost continuation")
            return result

    coordinator = NativeRetirementCoordinator(MissingReceipt())
    ok = callback_receipt(S.OK)
    with coordinator.attempt("fixture", M.GENERATION, 42, True, False) as step:
        assert step.action is A.PREFLIGHT and step.membership == 42
        stale = step
        step = coordinator.settle(step, ok)
        assert step.action is A.WITHDRAW
        assert raw.begin((99, "fixture", int(M.GENERATION), 43, True, False))[0] == 1
        assert raw.settle((stale.ticket, stale.sequence, int(stale.action), stale.target, ok))[0] == 2
        step = coordinator.settle(step, ok)
        assert step.action is A.COMMIT
        step = coordinator.settle(step, ok)
        step = coordinator.settle(step, ok)
        assert step.action is A.CLEANUP
        step = coordinator.settle(step, ("first", "second"))
        assert step.action is A.RETAIN_FAILURE and step.errors == ("first", "second")
        step = coordinator.settle(step, ok)
        assert step.action is A.PUBLISH_CLEANUP_FAILED and step.diagnostic == "first; second"
        step = coordinator.settle(step, ok)
        assert step.result is Result.OPERATION and step.status is S.ERROR
    assert coordinator.active() == 0 and "native plugin retirement continuation receipt" in caplog.text

    with coordinator.attempt("fixture", M.GENERATION, 42, True, True) as step:
        assert step.action is A.CLEANUP
        step = coordinator.settle(step, ())
        assert step.action is A.FINALIZE
        step = coordinator.settle(step, ok)
        assert step.result is Result.OPERATION and step.status is S.OK
    assert coordinator.active() == 0
    assert native_module.PluginRetirement(0).begin((1, "fixture", 0, 0, True, False))[0] == 4

    with pytest.raises(ValueError, match="unknown physical receipt") as exc:
        with coordinator.attempt("fixture", M.ROLLBACK, 52, False, False) as step:
            ticket = step.ticket
            raise ValueError("unknown physical receipt")
    assert "close refused" in str(exc.value.__notes__) and coordinator.active() == 1
    with pytest.raises(RuntimeError, match="admission remains unconfirmed"):
        with coordinator.attempt("other", M.VACANT, 0, True, False):
            pytest.fail("unconfirmed retirement admitted new attempt")
    # Reconcile the exact synthetic fixture effect, not another member.
    pending = raw.observe(ticket)
    step = raw.settle((ticket, pending[2], pending[3], pending[4], callback_receipt(S.ERROR, "explicit failure")))
    assert step[3] == int(A.DONE) and raw.close(ticket) == 0


def test_native_retirement_matches_actual_portable_reversible_and_committed_holds(factory, tmp_path, monkeypatch):
    import sys
    from pal.plugins.host import PluginHost
    from pal.shared import RuntimeStatus as S
    from tests.core_factory import build_core
    from tests.test_plugin_raii import _write_plugin

    outcomes = []
    for native in (False, True):
        runtime = tmp_path / str(native)
        root = runtime / "builtin"
        plugin_id = "retire_fixture"
        _write_plugin(root, plugin_id)
        db = setup_db(runtime)
        data = factory(db.db_path) if native else None
        ledger = []
        host = PluginHost(context=build_core().context, runtime_root=runtime, builtin_root=root,
                          services={"ledger": ledger}, native_data=data)
        refuse = True
        sys.path.insert(0, str(root))
        try:
            host.bootstrap()
            generation = host.generations[plugin_id]
            def deny(_handle):
                raise RuntimeError("private fixture reversible withdrawal")
            with monkeypatch.context() as patch:
                patch.setattr(host.context.execution_runtime, "unmount_subtree", deny)
                result = host.detach(plugin_id)
            assert result["status"] == S.ERROR and host.generations[plugin_id] is generation
            assert not generation.cleanup_started and generation.handle.mounted and host._record(plugin_id).attached
            def cleanup():
                if refuse:
                    raise RuntimeError("private fixture irreversible cleanup")
            generation.scope.defer(cleanup)
            failed = host.detach(plugin_id)
            assert failed["status"] == S.ERROR and generation.cleanup_started and not generation.handle.mounted
            assert host.generations[plugin_id] is generation and not host._record(plugin_id).attached
            refuse = False
            assert host.detach(plugin_id)["status"] == S.OK
            assert plugin_id not in host.generations
            if native:
                assert host._retirement is not None and host._retirement.active() == 0
                assert generation.cleanup.released
            outcomes.append(([entry[:2] for entry in ledger], result["status"], failed["status"]))
        finally:
            refuse = False
            host.shutdown()
            sys.path.remove(str(root))
            if data is not None:
                data.close()
            db.close()
    assert outcomes[0] == outcomes[1]


def test_native_scope_cleanup_recovers_exact_receipts_without_replaying(native_module, caplog):
    from pal.plugins.native_scope_cleanup import NativeScopeCleanup
    owner = native_module.PluginScopeCleanup(1)

    class LostReceipts:
        def __init__(self):
            self.lose_push = self.lose_begin = self.lose_settle = True

        def read(self):
            return owner.read()

        def head(self):
            return owner.head()

        def lookup(self, value):
            return owner.lookup(value)

        def settlement(self, value):
            return owner.settlement(value)

        def push(self, value):
            result = owner.push(value)
            if self.lose_push:
                self.lose_push = False
                raise RuntimeError("fixture lost registration")
            return result

        def begin(self, value):
            result = owner.begin(value)
            if self.lose_begin:
                self.lose_begin = False
                raise RuntimeError("fixture lost claim")
            return result

        def settle(self, value):
            result = owner.settle(value)
            if self.lose_settle:
                self.lose_settle = False
                raise RuntimeError("fixture lost settlement")
            return result

    stack = NativeScopeCleanup(LostReceipts())
    calls = []
    def earlier():
        calls.append("earlier")
    def later():
        calls.append("later")
        assert "already in progress" in stack.close(lambda _: None)[0]
    stack.register(earlier)
    stack.register(later)
    assert list(stack) == [earlier, later]
    assert stack.close(lambda _: None) == []
    assert stack.close(lambda _: None) == [] and calls == ["later", "earlier"]
    assert not stack and owner.read() == (0, ())
    assert all(f"native scope cleanup {label}" in caplog.text for label in ("registration", "claim", "settlement"))


def test_native_scope_cleanup_retains_unknown_settlement(native_module):
    from pal.plugins.native_scope_cleanup import NativeScopeCleanup
    owner = native_module.PluginScopeCleanup(1)

    class UnknownSettlement:
        def read(self): return owner.read()
        def head(self): return owner.head()
        def lookup(self, value): return owner.lookup(value)
        def push(self, value): return owner.push(value)
        def begin(self, value): return owner.begin(value)
        def settle(self, value):
            owner.settle(value)
            raise RuntimeError("fixture unknown settlement")
        def settlement(self, value):
            raise RuntimeError("fixture observation unavailable")

    stack = NativeScopeCleanup(UnknownSettlement())
    calls = []
    callback = lambda: calls.append("once")
    stack.register(callback)
    with pytest.raises(RuntimeError, match="unknown settlement"):
        stack.close(lambda _: None)
    assert owner.read() == (0, ()) and list(stack._payloads.values()) == [callback]
    with pytest.raises(RuntimeError, match="receipt remains unconfirmed"):
        stack.close(lambda _: None)
    assert calls == ["once"]
    assert native_module.PluginScopeCleanup(0).read()[0] == 4


def test_native_scope_rollback_exact_order_and_unknown_effect_receipt(native_module, caplog):
    from pal.plugins.native_scope_rollback import (NativeScopeRollbackCoordinator, RollbackAction as A, Result, phase_receipt)
    from pal.plugins.native_batch import callback_receipt
    from pal.core.registration_state import RegistrationPhase as P
    from pal.shared import RuntimeStatus as S
    owner = native_module.PluginScopeRollback(1)

    class LostReceipt:
        def __init__(self):
            self.missing = True
        def active(self): return owner.active()
        def lookup(self, value): return owner.lookup(value)
        def observe(self, value): return owner.observe(value)
        def begin(self, value): return owner.begin(value)
        def close(self, value): return owner.close(value)
        def settle(self, value):
            result = owner.settle(value)
            if value[2] == int(A.REVOKE) and self.missing:
                self.missing = False
                raise RuntimeError("fixture lost revocation")
            return result

    coordinator = NativeScopeRollbackCoordinator(LostReceipt())
    ok = callback_receipt(S.OK)
    with coordinator.attempt("fixture", True, True) as step:
        assert step.action is A.PREPARE
        step = coordinator.settle(step, ok)
        assert step.action is A.BEGIN_RETIREMENT
        step = coordinator.settle(step, phase_receipt(S.OK, P.WITHDRAWING))
        stale = step
        step = coordinator.settle(step, ok)
        assert step.action is A.UNMOUNT
        assert owner.settle((stale.ticket, stale.sequence, int(stale.action), stale.target, ok))[0] == 2
        step = coordinator.settle(step, callback_receipt(S.ERROR, "fixture"))
        assert step.action is A.DONE and step.errors == ("Rollback failed:\nfixture",)
    assert coordinator.active() == 0 and "native plugin scope rollback continuation receipt" in caplog.text

    with coordinator.attempt("fixture", True, True) as step:
        step = coordinator.settle(step, ok)
        step = coordinator.settle(step, phase_receipt(S.OK, P.WITHDRAWING))
        for action in (A.REVOKE, A.UNMOUNT, A.WITHDRAW_SURFACE, A.UNREGISTER, A.MARK_WITHDRAWN):
            assert step.action is action
            step = coordinator.settle(step, ok)
        assert step.action is A.CLOSE_STACK
        step = coordinator.settle(step, ())
        assert step.action is A.DROP_IMPORT
        step = coordinator.settle(step, ok)
        assert step.action is A.INSPECT_REGISTRATION
        step = coordinator.settle(step, phase_receipt(S.OK, P.CLEANING))
        assert step.action is A.CLOSE_REGISTRATION
        step = coordinator.settle(step, ok)
        assert step.result is Result.COMPLETE and not step.errors
    assert coordinator.active() == 0
    with coordinator.attempt("fixture", False, False) as step:
        assert step.action is A.DROP_IMPORT
        step = coordinator.settle(step, callback_receipt(S.ERROR, "failure"))
        assert step.errors == ("Import cleanup failed:\nfailure",)
    assert native_module.PluginScopeRollback(0).begin((1, "fixture", True, True))[0] == 4

    with pytest.raises(ValueError, match="unknown cleanup receipt") as exc:
        with coordinator.attempt("fixture", True, False) as step:
            ticket = step.ticket
            raise ValueError("unknown cleanup receipt")
    assert coordinator.active() == 1 and "close refused" in str(exc.value.__notes__)
    with pytest.raises(RuntimeError, match="admission remains unconfirmed"):
        with coordinator.attempt("other", False, False):
            pytest.fail("unconfirmed scope effect admitted another attempt")
    pending = owner.observe(ticket)
    owner.settle((ticket, pending[2], pending[3], pending[4], phase_receipt(S.ERROR, P.PREPARING, "explicit failure")))
    assert owner.close(ticket) == 0


def test_native_publication_receipts_and_rollback(native_module, caplog):
    from pal.plugins.native_publication import NativePublicationCoordinator, PublicationAction as A, RecordState, Result, bound_receipt
    from pal.plugins.native_batch import callback_receipt
    from pal.shared import RuntimeStatus as S
    owner = native_module.PluginPublication(1)

    class LostReceipt:
        missing = True
        def active(self): return owner.active()
        def lookup(self, value): return owner.lookup(value)
        def observe(self, value): return owner.observe(value)
        def begin(self, value): return owner.begin(value)
        def close(self, value): return owner.close(value)
        def settle(self, value):
            result = owner.settle(value)
            if value[2] == int(A.BIND_GENERATION) and self.missing:
                self.missing = False
                raise RuntimeError("fixture lost generation receipt")
            return result

    coordinator = NativePublicationCoordinator(LostReceipt())
    ok = callback_receipt(S.OK)
    with coordinator.attempt("fixture", "module", False, False, True, True, False) as step:
        for i in range(1, int(A.OBSERVER)):
            assert step.action == i
            if step.action is A.BIND_GENERATION:
                previous = step
                step = coordinator.settle(step, bound_receipt(S.OK, 17))
                assert step.membership == 17
                assert owner.settle((previous.ticket, previous.sequence, int(previous.action),
                                     previous.target, bound_receipt(S.OK, 17)))[0] == 2
            else:
                step = coordinator.settle(step, ok)
        assert step.action is A.OBSERVER
        step = coordinator.settle(step, callback_receipt(S.ERROR, "observer"))
        assert step.action is A.ROLLBACK
        step = coordinator.settle(step, (("cleanup",), 17))
        assert step.action is A.RETAIN_GENERATION and step.errors == ("cleanup",)
        step = coordinator.settle(step, ok)
        assert step.action is A.PUBLISH_FAILURE and step.diagnostic == "observer\ncleanup"
        assert step.record_state is RecordState.CLEANUP_FAILED
        step = coordinator.settle(step, ok)
        assert step.action is A.DONE and step.result is Result.COMPLETE and step.status == S.ERROR
    assert coordinator.active() == 0 and "native plugin publication continuation receipt" in caplog.text
    with coordinator.attempt("fixture", "module", False, False, True, True, False) as step:
        for i in range(1, 23):
            assert step.action == i
            step = coordinator.settle(step, bound_receipt(S.OK, 18) if step.action is A.BIND_GENERATION else ok)
        assert step.result is Result.COMPLETE and step.status == S.OK
    assert coordinator.active() == 0
    assert native_module.PluginPublication(0).begin((1, "fixture", "module", False, False, True, True, False))[0] == 4
    with pytest.raises(RuntimeError, match="unconfirmed effect") as exc:
        with coordinator.attempt("fixture", "module", False, False, True, True, False) as step:
            ticket = step.ticket
            callback_payload = object()
            coordinator.pin_effect(step, callback_payload)
            raise RuntimeError("unconfirmed effect")
    assert coordinator.active() == 1 and "close refused" in str(exc.value.__notes__)
    assert coordinator._pins[ticket] == [callback_payload]
    with pytest.raises(RuntimeError, match="admission remains unconfirmed"):
        with coordinator.attempt("other", "module", False, False, True, True, False):
            pytest.fail("unconfirmed publication admitted another attempt")
    pending = owner.observe(ticket)
    pending = owner.settle((ticket, pending[2], pending[3], pending[4], callback_receipt(S.ERROR, "load")))
    pending = owner.settle((ticket, pending[2], pending[3], pending[4], ((), 0)))
    pending = owner.settle((ticket, pending[2], pending[3], pending[4], ok))
    assert pending[3] == 0 and owner.close(ticket) == 0
