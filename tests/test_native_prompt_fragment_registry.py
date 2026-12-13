"""Passive contribution registry ownership, independent of callback execution."""
from __future__ import annotations

from dataclasses import dataclass
from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace

import pytest

from pal.core.prompt_fragment_registry import NativePromptFragmentRegistry, PromptFragmentRegistry
from pal.shared import PromptAssemblyContext, PromptFragment
from tests.test_native_live_bridge import native_module  # noqa: F401


@dataclass
class Provider:
    provider_id: str
    module_id: str

    def build_prompt_fragments(self, context: PromptAssemblyContext) -> list[PromptFragment]:
        return [PromptFragment(section="persona", title="Example", content=self.provider_id,
                               priority=10, metadata={"prompt_target": "developer"})]


def inventory(registry):
    return {"providers": [[p.provider_id, p.module_id] for p in registry.list_for_prompt()],
            "by_module": dict(registry.by_module)}


def test_native_registry_matches_portable_and_owns_order(native_module):
    portable = PromptFragmentRegistry()
    native = NativePromptFragmentRegistry(native_module)
    a, b, c = Provider("a", "m"), Provider("b", "n"), Provider("c", "m")
    collision = Provider("a", "other")
    for registry in (portable, native):
        for provider in (a, b, c, a):
            registry.register(provider)
        with pytest.raises(ValueError, match=r"already registered: a \(owner=m, candidate=other\)"):
            registry.register(collision)
    assert inventory(native) == inventory(portable)
    assert native._owner.read() == (0, (("a", "m"), ("b", "n"), ("c", "m")), ("m", "n"))
    # Callback storage order is not registry authority.
    native._callbacks = dict(reversed(tuple(native._callbacks.items())))
    assert inventory(native) == inventory(portable)
    view = native.providers
    assert tuple(view) == ("a", "b", "c")
    native.by_module["m"].clear()
    assert inventory(native) == inventory(portable)
    states = [inventory(native)]
    for registry in (portable, native):
        registry.unregister("missing")
        registry.unregister("b")
    assert inventory(native) == inventory(portable)
    assert native.by_module["n"] == []
    states.append(inventory(native))
    for registry in (portable, native):
        registry.register(b)
    assert inventory(native) == inventory(portable)
    states.append(inventory(native))
    assert native.unregister_module("m") == portable.unregister_module("m") == ["a", "c"]
    assert native.unregister_module("missing") == portable.unregister_module("missing") == []
    assert inventory(native) == inventory(portable)
    states.append(inventory(native))
    native.register(a)
    portable.register(a)
    assert inventory(native) == inventory(portable)
    states.append(inventory(native))

    import os
    if legacy_root := os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT"):
        import json
        import subprocess
        import sys
        from pathlib import Path
        legacy = Path(legacy_root).resolve()
        program = """
import json, sys
from pathlib import Path
from types import SimpleNamespace
from pal.core import prompt_fragment_registry as module
assert Path(module.__file__).resolve().is_relative_to(Path(sys.argv[1]) / "src")
registry = module.PromptFragmentRegistry()
a,b,c = [SimpleNamespace(provider_id=i,module_id=m) for i,m in (("a","m"),("b","n"),("c","m"))]
states = []
def capture():
    states.append({"providers": [[p.provider_id,p.module_id] for p in registry.list_for_prompt()],
                   "by_module": {key:list(value) for key,value in registry.by_module.items()}})
for item in (a,b,c,a):
    registry.register(item)
capture()
registry.unregister("missing")
registry.unregister("b")
capture()
registry.register(b)
capture()
registry.unregister_module("m")
registry.unregister_module("missing")
capture()
registry.register(a)
capture()
print(json.dumps(states))
"""
        oracle = subprocess.run([sys.executable, "-c", program, str(legacy)], cwd=legacy,
            env={**os.environ, "PYTHONPATH": os.pathsep.join((str(legacy / "src"), str(legacy)))},
            text=True, capture_output=True, check=True, timeout=10)
        assert json.loads(oracle.stdout) == states


def test_native_registry_preserves_quiescent_worker_withdrawal_and_callback_binding(native_module):
    registry = NativePromptFragmentRegistry(native_module)
    provider = Provider("one", "m")
    registry.register(provider)
    # The existing plugin host drains its lifecycle on a Python worker.
    # Portal serializes these passive calls under the same interpreter.
    with ThreadPoolExecutor(max_workers=1) as executor:
        assert executor.submit(registry.list_for_prompt).result() == (provider,)
        assert executor.submit(registry.unregister_module, "m").result() == ["one"]
    assert registry.list_for_prompt() == ()
    registry.register(provider)
    assert native_module.PromptFragmentRegistry(2).read()[0] == 3
    provider.module_id = "changed"
    with pytest.raises(RuntimeError, match="identity mismatch"):
        registry.list_for_prompt()
    provider.module_id = "m"
    assert registry.list_for_prompt() == (provider,)


def test_native_registry_contributes_in_committed_order(native_module):
    from tests.legacy_host.prompt_compiler import PromptCompiler
    from pal.core.native_prompt_layout import NativePromptLayout

    registry = NativePromptFragmentRegistry(native_module)
    providers = (Provider("second", "a"), Provider("first", "b"))
    for provider in providers:
        registry.register(provider)
    registry._callbacks = dict(reversed(tuple(registry._callbacks.items())))
    compiler = PromptCompiler(SimpleNamespace(prompt_fragment_registry=registry, execution_runtime=None),
                              NativePromptLayout(native_module))
    fragments = compiler.collect_prompt_fragments(PromptAssemblyContext())
    assert [item.content for item in fragments] == ["second", "first"]
    assert [item.metadata["source_provider"] for item in fragments] == ["second", "first"]


def test_native_registry_requires_bound_contract():
    with pytest.raises(RuntimeError, match="registry unavailable"):
        NativePromptFragmentRegistry(SimpleNamespace())


def test_native_bootstrap_binds_prompt_registry_without_starting_runtime(native_module, tmp_path, monkeypatch):
    import asyncio
    from tests.legacy_host.service import compose_runtime
    from tests.legacy_host.native_profile import _PILOTS
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)

    async def run():
        wizard = WizardService()
        provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True)
        try:
            registry = handle.core.context.prompt_fragment_registry
            assert isinstance(registry, NativePromptFragmentRegistry)
            ids = [provider.provider_id for provider in registry.list_for_prompt()]
            assert "identity.prompt.default" in ids
            assert "memory.prompt.default" in ids
            assert ids == [entry[0] for entry in registry._owner.read()[1]]
        finally:
            await handle.stop_async()
    asyncio.run(run())
