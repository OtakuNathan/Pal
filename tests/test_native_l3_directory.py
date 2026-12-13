"""Native L3 directory owns membership and selection, not plugin callbacks."""
from __future__ import annotations

import asyncio
import random

import pytest

from pal.memory.native_providers import NativeL3PluginRegistry, NativeL3ProviderSelector
from pal.memory.providers import L3PluginRegistry
from pal.memory.repository import L3ProviderSelector
from pal.memory.service import DetachedL3Provider, MemoryService
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_l3_owner_receipts(native_module):
    for version in (1, 999):
        invalid = native_module.L3Directory(version)
        assert invalid.selection() == (2, "")
        assert invalid.claim(("one", 1)) == (2, 0, 0)
    owner = native_module.L3Directory(2)
    assert owner.selection() == (0, "null_l3")
    for invalid_id in ("", ".x", "-x", "bad name", "中文", "a\0", "a:b"):
        assert owner.validate(invalid_id) == (2, 0, 0)
        assert owner.claim((invalid_id, 1)) == (2, 0, 0)
    code, ticket, payload = owner.claim(("One-1._", 1))
    assert code == 0 and ticket > 0 and payload == 1
    assert owner.validate("One-1._") == (1, ticket, 1)
    assert owner.claim(("One-1._", 2)) == (1, ticket, 1)
    assert owner.adopt(("One-1._", True)) == (0, "One-1._")
    assert owner.adopt(("other", True)) == (0, "One-1._")
    assert owner.release(("One-1._", ticket)) == (0, ticket, 1)
    assert owner.selection() == (0, "One-1._")
    code, replacement, _ = owner.claim(("One-1._", 2))
    assert code == 0 and replacement > ticket
    assert owner.release(("One-1._", ticket)) == (0, 0, 0)
    assert owner.lookup("One-1._") == (0, replacement, 2)


@pytest.mark.parametrize("seed", range(5))
def test_native_l3_directory_matches_legacy_membership_and_selection(native_module, seed):
    rng = random.Random(seed)
    legacy = L3PluginRegistry()
    native = NativeL3PluginRegistry(native_module)
    ls = L3ProviderSelector(legacy.require)
    ns = native.selector()
    plugins = [DetachedL3Provider(provider_id=name) for name in ("one", "two", "Three-4", "null_l3") for _ in range(3)]
    names = ("one", "two", "Three-4", "null_l3", "missing")

    def outcome(action):
        try:
            return action()
        except (ValueError, KeyError) as error:
            return type(error), str(error)

    for _ in range(400):
        plugin = rng.choice(plugins)
        name = rng.choice(names)
        operation = rng.randrange(6)
        if operation == 0:
            assert outcome(lambda: legacy.register(plugin)) == outcome(lambda: native.register(plugin))
        elif operation == 1:
            legacy.unregister(plugin)
            native.unregister(plugin)
        elif operation == 2:
            module_id = f"l3.{plugin.provider_id}" if rng.getrandbits(1) else "foreign"
            assert outcome(lambda: legacy.validate(plugin, module_id=module_id)) == outcome(lambda: native.validate(plugin, module_id=module_id))
        elif operation == 3:
            ls._adopt(name)
            ns._adopt(name)
        elif operation == 4:
            ls.adopt_default(name)
            ns.adopt_default(name)
        else:
            assert native.get(name) is legacy.get(name)
        assert tuple(native.plugins) == tuple(legacy.plugins)
        assert all(native.get(key) is value for key, value in legacy.plugins.items())
        assert ns.active_provider_id == ls.active_provider_id
        if ls.active_provider_id in legacy.plugins:
            assert ns.resolve() is ls.resolve()
        else:
            assert outcome(ns.resolve) == outcome(ls.resolve)
    assert len(native._payloads) == len(legacy.plugins)


def test_memory_facade_keeps_native_selection_when_provider_withdrawn(native_module):
    registry = NativeL3PluginRegistry(native_module)
    memory = MemoryService(providers=registry, l2_store=None)
    assert isinstance(memory.l3_selector, NativeL3ProviderSelector)
    assert memory.l3_selector.active_provider_id == "null_l3"
    one, other = DetachedL3Provider(provider_id="one"), DetachedL3Provider(provider_id="other")
    memory.register_l3_provider(one)
    memory.register_l3_provider(other)
    assert memory.l3_selector.resolve() is one
    borrowed = memory.borrow_context()
    assert borrowed.providers is registry and borrowed.l3_selector is memory.l3_selector
    memory.unregister_l3_provider(one)
    assert registry.get("one") is None
    assert borrowed.l3_selector.active_provider_id == "one"
    with pytest.raises(KeyError, match="unknown l3 provider: one"):
        memory.l3_selector.resolve()
    replacement = DetachedL3Provider(provider_id="one")
    memory.register_l3_provider(replacement)
    memory.unregister_l3_provider(one)
    assert memory.l3_selector.resolve() is replacement
    assert borrowed.l3_selector.resolve() is replacement
    detached = registry.plugins
    detached.clear()
    assert registry.get("one") is replacement


def test_native_l3_missing_receipts_reconcile_exact_bindings(native_module):
    registry = NativeL3PluginRegistry(native_module)
    owner = registry._owner
    plugin = DetachedL3Provider(provider_id="one")

    class LostClaim:
        def __getattr__(self, name):
            return getattr(owner, name)

        def claim(self, value):
            owner.claim(value)
            raise OSError("lost claim receipt")

    registry._owner = LostClaim()
    with pytest.raises(OSError, match="lost claim receipt"):
        registry.register(plugin)
    assert not registry.plugins and not registry._payloads

    registry._owner = owner
    registry.register(plugin)

    class LostRelease:
        def __getattr__(self, name):
            return getattr(owner, name)

        def release(self, value):
            owner.release(value)
            raise OSError("lost withdrawal receipt")

    registry._owner = LostRelease()
    with pytest.raises(OSError, match="lost withdrawal receipt"):
        registry.unregister(plugin)
    assert not registry.plugins and not registry._payloads


def test_actual_native_bootstrap_binds_l3_directory(native_module, tmp_path, monkeypatch):
    from tests.legacy_host.service import compose_runtime
    from tests.legacy_host.native_profile import _PILOTS
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)

    async def run():
        wizard = WizardService()
        root = wizard.provision_stub_runtime(tmp_path / "runtime")
        handle = compose_runtime(wizard=wizard, registration=root.registration,
                                 database=root.database, native_core=True)
        try:
            memory = handle.memory_service
            registry = memory.providers
            selector = memory.l3_selector
            assert isinstance(registry, NativeL3PluginRegistry)
            assert isinstance(selector, NativeL3ProviderSelector)
            assert selector._owner is registry._owner
            assert registry.get("null_l3") is not None
            selected = selector.active_provider_id
            assert selector.resolve() is registry.require(selected)
            plugin = DetachedL3Provider(provider_id="fixture_directory")
            memory.register_l3_provider(plugin)
            assert registry.get(plugin.provider_id) is plugin
            if selected == "null_l3":
                assert selector.resolve() is plugin
            else:
                assert selector.active_provider_id == selected
            memory.unregister_l3_provider(plugin)
            assert registry.get(plugin.provider_id) is None
        finally:
            await handle.stop_async()

    asyncio.run(run())


def test_native_l3_preserves_real_committed_catalog_binding(native_module, tmp_path):
    from pal.memory.contracts import L3BatchCommitRequest
    from pal.memory.embedding import HashingEmbedder
    from pal.memory.storage import MemoryStorage
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin

    storage = MemoryStorage(tmp_path / "m")
    generation = storage.create_initial()
    registry = NativeL3PluginRegistry(native_module)
    memory = MemoryService(providers=registry, l2_store=None)
    null = registry.require("null_l3")
    skipped = null.commit_batch(L3BatchCommitRequest("ignored", ()))
    assert skipped.status == "skipped" and not skipped.results
    first = DetachedL3Provider(provider_id="temporary")
    memory.register_l3_provider(first)
    assert memory.l3_selector.resolve() is first
    provider = SQLiteVecL3Plugin(memory, repository=storage.open(), embedder=HashingEmbedder())
    try:
        memory.register_l3_provider(provider)
        assert memory.l3_selector.resolve() is provider
        assert memory.l3_selector.active_provider_id == storage.active_provider_id()
        with pytest.raises(RuntimeError, match="committed memory generation"):
            memory.adopt_l3_generation(provider.provider_id, "uncommitted")
        assert memory.l3_selector.resolve() is provider
        memory.adopt_l3_generation(provider.provider_id, generation)
        assert memory.l3_selector.resolve() is provider
        assert provider.repository.generation_id == generation
        actual_ready = provider.generation_is_bound(generation)
        assert memory.is_l3_generation_bound(provider.provider_id, generation) == actual_ready
        assert not memory.is_l3_generation_bound(provider.provider_id, "uncommitted")
        foreign_storage = MemoryStorage(tmp_path / "foreign")
        foreign_storage.create_initial()
        foreign = SQLiteVecL3Plugin(memory, repository=foreign_storage.open(), provider_id="foreign",
                                    embedder=HashingEmbedder())
        try:
            with pytest.raises(ValueError, match="cannot replace the committed Memory catalog"):
                memory.register_l3_provider(foreign)
            assert registry.get("foreign") is None
            assert memory.l3_selector.resolve() is provider
        finally:
            foreign.repository.close()
    finally:
        provider.repository.close()


def test_native_l3_directory_accepts_existing_serialized_adapter_threads(native_module):
    from concurrent.futures import ThreadPoolExecutor

    registry = NativeL3PluginRegistry(native_module)
    providers = [DetachedL3Provider(provider_id=f"p{i}") for i in range(40)]
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(registry.register, providers))
        assert all(registry.get(provider.provider_id) is provider for provider in providers)
        list(pool.map(registry.unregister, providers))
    assert not registry.plugins and not registry._payloads


def test_native_l3_catalog_identity_preserves_per_service_scope(native_module, tmp_path):
    from pal.memory.native_providers import NativeL3CatalogIdentity
    from pal.memory.providers import L3CatalogIdentity

    registry = NativeL3PluginRegistry(native_module)
    legacy = L3CatalogIdentity()
    native = registry.catalog_identity()
    same_path = tmp_path / "a" / "." / "archive.sqlite3"
    path = tmp_path / "a" / "archive.sqlite3"
    other = tmp_path / "b" / "archive.sqlite3"
    for guard in (legacy, native):
        guard.validate(path)
        guard.validate(other)  # observation must not bind
        guard.record(path)
        guard.record(same_path)
        with pytest.raises(ValueError, match="cannot replace the committed Memory catalog"):
            guard.validate(other)
        with pytest.raises(ValueError, match="cannot replace the committed Memory catalog"):
            guard.record(other)
        guard.validate(path)
    assert native._owner.observe((b"x\0y", True)) == 1
    assert native_module.L3CatalogIdentity(999).observe((b"path", True)) == 1
    memory = MemoryService(providers=registry, l2_store=None)
    assert isinstance(memory._l3_catalog, NativeL3CatalogIdentity)
    memory._l3_catalog.record(path)
    borrowed = memory.borrow_context()
    assert borrowed.providers is memory.providers and borrowed.l3_selector is memory.l3_selector
    assert isinstance(borrowed._l3_catalog, NativeL3CatalogIdentity)
    borrowed._l3_catalog.validate(other)  # distinct per-context scope, as in legacy
    borrowed._l3_catalog.record(other)
    with pytest.raises(ValueError):
        memory._l3_catalog.validate(other)


def test_native_l3_generation_facts_match_independent_policy(native_module):
    from itertools import product
    from pal.memory.swap_state import binding_ready

    registry = NativeL3PluginRegistry(native_module)
    native = registry.selector()
    legacy = L3ProviderSelector(L3PluginRegistry().require)
    for selected, requested, catalog_provider, requested_generation, catalog_generation in product(
            ("one", "two"), ("one", "two"), ("one", "two"), ("g1", "g2"), ("g1", "g2")):
        native._adopt(selected)
        legacy._adopt(selected)
        args = dict(catalog_provider=catalog_provider, catalog_generation=catalog_generation)
        assert native.is_committed(requested, requested_generation, **args) == legacy.is_committed(
            requested, requested_generation, **args) == (
                requested == catalog_provider and requested_generation == catalog_generation)
        for ready in (True, False):
            args = dict(repository_generation=catalog_generation, backend_ready=ready)
            assert native.is_bound(requested, requested_generation, **args) == legacy.is_bound(
                requested, requested_generation, **args) == binding_ready(
                    requested_generation == catalog_generation, ready, selected == requested)
    invalid = native_module.L3Directory(999)
    assert invalid.committed(("one", "g1", "one", "g1")) == (2, False)
    assert invalid.bound(("one", "g1", "g1", True)) == (2, False)


def test_native_l3_catalog_record_refusal_compensates_exact_registration(native_module, tmp_path, monkeypatch):
    from pal.memory.embedding import HashingEmbedder
    from pal.memory.storage import MemoryStorage
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin

    storage = MemoryStorage(tmp_path / "candidate")
    storage.create_initial()
    memory = MemoryService(providers=NativeL3PluginRegistry(native_module), l2_store=None)
    candidate = SQLiteVecL3Plugin(memory, repository=storage.open(), embedder=HashingEmbedder())
    guard = memory._l3_catalog
    original_record = guard.record

    def competing_record(path):
        # A different catalog becomes bound after the preliminary validation.
        original_record(tmp_path / "different" / "archive.sqlite3")
        original_record(path)

    monkeypatch.setattr(guard, "record", competing_record)
    try:
        with pytest.raises(ValueError, match="cannot replace the committed Memory catalog"):
            memory.register_l3_provider(candidate)
        assert memory.providers.get(candidate.provider_id) is None
        assert tuple(memory.providers.plugins) == ("null_l3",)
        assert memory.l3_selector.active_provider_id == "null_l3"
    finally:
        candidate.repository.close()


def test_l3_native_binding_receipts_are_exact(native_module):
    owner = native_module.L3Directory(2)
    _, mount, payload = owner.claim(("candidate", 1))
    request = ("candidate", "g1", "candidate", "g1", mount, payload, b"catalog")
    assert owner.begin_binding(("candidate", "g1", "different", "g1", mount, payload, b"catalog"))[0] == 1
    assert owner.begin_binding(("candidate", "g1", "candidate", "g1", mount + 1, payload, b"catalog"))[0] == 3
    identity = owner.begin_binding(request)
    assert identity[0] == 0 and identity[1] and identity[2:] == (mount, payload, "candidate", "g1")
    assert owner.binding() == identity
    assert owner.begin_binding(request)[0] == 2
    assert owner.claim(("other", 2))[0] == 5
    assert owner.release(("candidate", mount))[0] == 5
    assert owner.adopt(("other", False))[0] == 5
    for field, replacement in ((1, identity[1]+1), (2, mount+1), (3, payload+1), (4, "foreign"), (5, "g2")):
        bad = list(identity)
        bad[field] = replacement
        assert owner.settle_binding((tuple(bad), True, "candidate", "g1", "g1", b"catalog", True))[0] == 3
        assert owner.binding() == identity
        assert owner.selection() == (0, "null_l3")
    assert owner.settle_binding((identity, False, "", "", "", b"", False)) == identity
    assert owner.binding() == (0, 0, 0, 0, "", "")
    for facts, code in (
        (("candidate", "g1", "g1", b"different", True), 6),
        (("other", "g1", "g1", b"catalog", True), 6),
        (("candidate", "g2", "g1", b"catalog", True), 6),
        (("candidate", "g1", "g2", b"catalog", True), 7),
        (("candidate", "g1", "g1", b"catalog", False), 8),
    ):
        current = owner.begin_binding(request)
        assert current[1] > identity[1]
        assert owner.settle_binding((identity, True, *facts))[0] == 3
        result = owner.settle_binding((current, True, *facts))
        assert result[0] == code and result[1:] == current[1:]
        assert owner.binding()[1] == 0
        assert owner.selection() == (0, "null_l3")
    final = owner.begin_binding(request)
    assert owner.settle_binding((final, True, "candidate", "g1", "g1", b"catalog", True)) == final
    assert owner.selection() == (0, "candidate")
    assert owner.release(("candidate", mount))[0] == 0
    assert owner.claim(("candidate", 2))[0] == 0
    assert owner.begin_binding(request)[0] == 3


@pytest.fixture
def native_binding_memory(native_module, tmp_path):
    from pal.memory.embedding import HashingEmbedder
    from pal.memory.storage import MemoryStorage
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin

    storage = MemoryStorage(tmp_path / "memory")
    generation = storage.create_initial()
    registry = NativeL3PluginRegistry(native_module)
    memory = MemoryService(providers=registry, l2_store=None)
    provider = SQLiteVecL3Plugin(memory, repository=storage.open(), embedder=HashingEmbedder())
    try:
        memory.register_l3_provider(provider)
        memory.l3_selector._adopt("null_l3")
        yield memory, registry, provider, generation
    finally:
        provider.repository.close()


def test_real_l3_binding_callback_runs_without_adapter_lock_and_cannot_unmount(native_binding_memory, monkeypatch):
    from concurrent.futures import ThreadPoolExecutor

    memory, registry, provider, generation = native_binding_memory
    original = provider.bind_generation
    calls = []

    def callback(value):
        calls.append(value)
        assert registry._owner.binding()[1]
        with ThreadPoolExecutor(max_workers=1) as pool:
            # Another adapter thread must not wait for a lock held across I/O.
            assert pool.submit(registry.get, provider.provider_id).result(timeout=3) is provider
            with pytest.raises(RuntimeError, match="code=5"):
                pool.submit(registry.unregister, provider).result(timeout=3)
        assert registry.get(provider.provider_id) is provider
        with pytest.raises(RuntimeError, match="code=5"):
            registry.register(DetachedL3Provider(provider_id="competing"))
        assert registry.get("competing") is None
        original(value)

    monkeypatch.setattr(provider, "bind_generation", callback)
    monkeypatch.setattr(memory.l3_selector, "_adopt", lambda _: pytest.fail("Python committed provider selection"))
    memory.adopt_l3_generation(provider.provider_id, generation)
    assert calls == [generation]
    assert registry._owner.binding()[1] == 0
    assert memory.l3_selector.resolve() is provider
    memory.unregister_l3_provider(provider)
    assert registry.get(provider.provider_id) is None


def test_real_l3_binding_failure_releases_exact_work_and_never_selects(native_binding_memory, monkeypatch):
    memory, registry, provider, generation = native_binding_memory
    original = provider.bind_generation
    calls = []

    def reject(value):
        calls.append(value)
        raise OSError("provider rejected binding")

    monkeypatch.setattr(provider, "bind_generation", reject)
    with pytest.raises(OSError, match="provider rejected binding"):
        memory.adopt_l3_generation(provider.provider_id, generation)
    assert calls == [generation]
    assert registry._owner.binding()[1] == 0
    assert memory.l3_selector.active_provider_id == "null_l3"
    monkeypatch.setattr(provider, "bind_generation", original)
    memory.adopt_l3_generation(provider.provider_id, generation)
    assert memory.l3_selector.resolve() is provider


@pytest.mark.parametrize("changed", ("catalog", "repository", "backend"))
def test_real_l3_binding_refuses_changed_post_callback_evidence(native_binding_memory, monkeypatch, changed):
    memory, registry, provider, generation = native_binding_memory
    original = provider.bind_generation
    calls = []
    storage = provider.storage
    current = storage.committed_binding
    after = False

    def report():
        return ("superseded", provider.provider_id) if after and changed == "catalog" else current()

    def callback(value):
        nonlocal after
        calls.append(value)
        original(value)
        after = True
        if changed == "repository":
            provider.repository.generation_id = "unproven"
        elif changed == "backend":
            monkeypatch.setattr(provider, "generation_is_bound", lambda _: False)

    monkeypatch.setattr(storage, "committed_binding", report)
    monkeypatch.setattr(provider, "bind_generation", callback)
    try:
        with pytest.raises(RuntimeError, match={"catalog": "catalog changed", "repository": "repository binding mismatch", "backend": "backend not ready"}[changed]):
            memory.adopt_l3_generation(provider.provider_id, generation)
        assert calls == [generation]
        assert memory.l3_selector.active_provider_id == "null_l3"
        assert registry._owner.binding()[1] == 0
    finally:
        provider.repository.generation_id = generation


def test_native_l3_lost_binding_receipts_do_not_replay_provider(native_binding_memory, monkeypatch):
    _, registry, provider, generation = native_binding_memory
    owner = registry._owner
    original = provider.bind_generation
    calls = []

    def callback(value):
        calls.append(value)
        original(value)

    monkeypatch.setattr(provider, "bind_generation", callback)

    class LostBegin:
        def __getattr__(self, name):
            return getattr(owner, name)

        def begin_binding(self, request):
            owner.begin_binding(request)
            raise OSError("lost admission")

    registry._owner = LostBegin()
    with pytest.raises(OSError, match="lost admission"):
        registry.bind_generation(provider.provider_id, generation)
    assert not calls and owner.binding()[1] == 0 and owner.selection()[1] == "null_l3"

    class LostSettle:
        def __getattr__(self, name):
            return getattr(owner, name)

        def settle_binding(self, receipt):
            owner.settle_binding(receipt)
            raise OSError("lost settlement")

    registry._owner = LostSettle()
    with pytest.raises(OSError, match="lost settlement"):
        registry.bind_generation(provider.provider_id, generation)
    assert calls == [generation]
    assert owner.binding()[1] == 0
    assert owner.selection()[1] == provider.provider_id


def test_native_l3_registration_racing_binding_compensates_exact_candidate(native_binding_memory, monkeypatch):
    import os

    memory, registry, provider, generation = native_binding_memory
    original_register = registry.register
    owner = registry._owner
    _, mount, payload = owner.lookup(provider.provider_id)
    admitted = None

    def competing_register(plugin):
        nonlocal admitted
        original_register(plugin)
        admitted = owner.begin_binding((provider.provider_id, generation, provider.provider_id, generation,
                                        mount, payload, os.fsencode(provider.storage.catalog_path)))
        assert admitted[0] == 0

    monkeypatch.setattr(registry, "register", competing_register)
    candidate = DetachedL3Provider(provider_id="late")
    try:
        with pytest.raises(RuntimeError, match="code=5"):
            memory.register_l3_provider(candidate)
        assert admitted is not None and owner.binding() == admitted
        assert registry.get("late") is None
        assert registry.get(provider.provider_id) is provider
        assert memory.l3_selector.active_provider_id == "null_l3"
    finally:
        if admitted is not None:
            assert owner.settle_binding((admitted, False, "", "", "", b"", False)) == admitted


def test_native_l3_rejects_foreign_selector_at_composition(native_module):
    registry = NativeL3PluginRegistry(native_module)
    other = NativeL3PluginRegistry(native_module)
    with pytest.raises(RuntimeError, match="does not match its directory"):
        MemoryService(providers=registry, l3_selector=other.selector(), l2_store=None)
    assert not registry.plugins


def test_real_memory_swap_settles_native_provider_identity(native_module, tmp_path):
    from pal.memory.capabilities import register_with_core as register_memory
    from pal.memory.contracts import L3CommitRequest
    from pal.memory.embedding import HashingEmbedder
    from pal.memory.storage import MemoryStorage
    from pal.plugins.l3.capabilities import register_with_core as register_l3
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
    from tests.core_factory import build_core

    storage = MemoryStorage(tmp_path / "memory")
    old = storage.create_initial()
    core = build_core()
    registry = NativeL3PluginRegistry(native_module)
    memory = MemoryService(providers=registry, l2_store=None)
    handle = register_memory(core.context, memory)
    source = SQLiteVecL3Plugin(memory, repository=storage.open(), embedder=HashingEmbedder())
    target = SQLiteVecL3Plugin(memory, repository=storage.open(), provider_id="replacement",
                                embedder=HashingEmbedder(dimension=16))
    register_l3(core.context, source)
    register_l3(core.context, target)
    committed = source.commit(L3CommitRequest(kind="fact", title="original", summary="original", search_text="original"))
    assert committed.status == "ok"

    async def command(operation, **params):
        return await core.context.configuration_operations[f"memory.{operation}"][1](params)

    async def run():
        try:
            started = await command("swap", name="replacement")
            job_id = started["state"]["job_id"]
            async with asyncio.timeout(15):
                while True:
                    result = await command("swap-status", job_id=job_id)
                    if not result["state"]["running"]:
                        break
                    await asyncio.sleep(0.005)
            assert result["status"] == "ok", result
            assert result["state"]["phase"] == "complete"
            assert storage.current() != old
            assert storage.active_provider_id() == "replacement"
            assert memory.l3_selector.resolve() is target
            assert registry._owner.binding()[1] == 0
            assert memory.is_l3_generation_bound("replacement", storage.current())
            assert target.repository.get_document(committed.document_id)["summary"] == "original"
        finally:
            await handle.quiesce_async()

    try:
        asyncio.run(run())
    finally:
        for provider in (source, target):
            provider.repository.close()
        core.close()
        core.context.execution_runtime.shutdown()


def test_native_l3_binding_rejects_provider_replaced_during_fact_capture(native_binding_memory, monkeypatch):
    memory, registry, provider, generation = native_binding_memory
    replacement = DetachedL3Provider(provider_id=provider.provider_id)
    storage = provider.storage
    current = storage.committed_binding
    replaced = False

    def capture():
        nonlocal replaced
        value = current()
        if not replaced:
            replaced = True
            registry.unregister(provider)
            registry.register(replacement)
        return value

    monkeypatch.setattr(storage, "committed_binding", capture)
    monkeypatch.setattr(provider, "bind_generation", lambda _: pytest.fail("stale provider performed I/O"))
    with pytest.raises(RuntimeError, match="stale"):
        memory.adopt_l3_generation(provider.provider_id, generation)
    assert registry.get(provider.provider_id) is replacement
    assert registry._owner.binding()[1] == 0
    assert memory.l3_selector.active_provider_id == "null_l3"


@pytest.mark.parametrize("native", [False, True])
def test_generation_directory_uses_detached_provider_facts_only(native_module, tmp_path, native):
    from pal.memory.embedding import HashingEmbedder
    from pal.memory.storage import MemoryStorage
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin

    storage = MemoryStorage(tmp_path)
    generation = storage.create_initial()
    registry = NativeL3PluginRegistry(native_module) if native else L3PluginRegistry()
    memory = MemoryService(providers=registry, l2_store=None)
    actual = SQLiteVecL3Plugin(memory, repository=storage.open(), embedder=HashingEmbedder())

    class FactsOnly:
        catalog_identity = actual.catalog_identity
        registration_facts = actual.registration_facts
        binding_facts = actual.binding_facts
        backend_binding_facts = actual.backend_binding_facts
        bind_generation = actual.bind_generation

        @property
        def repository(self):
            pytest.fail("directory reached into backend repository")

        @property
        def storage(self):
            pytest.fail("directory reached into backend catalog")

    class Provider:
        provider_id = actual.provider_id
        mounted = True
        generation_port = FactsOnly()

    provider = Provider()
    try:
        memory.register_l3_provider(provider)
        assert memory.l3_selector.resolve() is provider
        memory.l3_selector._adopt("null_l3")
        memory.adopt_l3_generation(provider.provider_id, generation)
        assert memory.l3_selector.resolve() is provider
        assert memory.is_l3_generation_bound(provider.provider_id, generation)
        assert not memory.is_l3_generation_bound(provider.provider_id, "other")
        memory.unregister_l3_provider(provider)
    finally:
        actual.repository.close()


def test_provider_binding_facts_use_one_committed_catalog_snapshot(native_binding_memory, monkeypatch):
    _, _, provider, generation = native_binding_memory
    storage = provider.storage
    assert storage.committed_binding() == (generation, provider.provider_id)

    def forbidden(*args):
        pytest.fail("provider fact capture used a separate catalog lookup")

    monkeypatch.setattr(storage, "current", forbidden)
    monkeypatch.setattr(storage, "provider_for_generation", forbidden)
    registration = provider.registration_facts()
    assert registration.catalog_path == storage.catalog_path
    assert registration.selected_provider == provider.provider_id
    binding = provider.binding_facts(generation)
    assert binding.catalog_path == registration.catalog_path
    assert (binding.catalog_generation, binding.catalog_provider) == (generation, provider.provider_id)
    assert binding.backend.repository_generation == generation
    assert binding.backend.ready
    assert storage.active_provider_id() == provider.provider_id


@pytest.mark.parametrize("native", [False, True])
def test_provider_registration_fact_failure_withdraws_exact_publication(native_module, tmp_path, monkeypatch, native):
    from pal.memory.embedding import HashingEmbedder
    from pal.memory.storage import MemoryStorage
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin

    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    registry = NativeL3PluginRegistry(native_module) if native else L3PluginRegistry()
    memory = MemoryService(providers=registry, l2_store=None)
    provider = SQLiteVecL3Plugin(memory, repository=storage.open(), embedder=HashingEmbedder())

    def refused():
        raise OSError("catalog observation refused")

    monkeypatch.setattr(provider, "registration_facts", refused)
    try:
        with pytest.raises(OSError, match="catalog observation refused"):
            memory.register_l3_provider(provider)
        assert registry.get(provider.provider_id) is None
        assert tuple(registry.plugins) == ("null_l3",)
        assert memory.l3_selector.active_provider_id == "null_l3"
    finally:
        provider.repository.close()
