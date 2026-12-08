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
    invalid = native_module.L3Directory(999)
    assert invalid.selection() == (2, "")
    assert invalid.claim(("one", 1)) == (2, 0, 0)
    owner = native_module.L3Directory(1)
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
    from pal.bootstrap import compose_runtime
    from pal.core.native_profile import _PILOTS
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
