"""The existing passive checklist facade bound to the actual Portal owner."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace

import pytest

from pal.checklist.native_service import NativeChecklistService, native_checklist_factory
from pal.checklist.runtime_state import ChecklistRuntimeStatePort
from pal.checklist.service import ChecklistService
from pal.plugins.contracts import PluginBuildContext
from pal.plugins_builtin.checklist import runtime as plugin_runtime
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_checklist_facade_matches_existing_and_restore_is_one_use(native_module):
    native = NativeChecklistService(native_module)
    legacy = ChecklistService()
    assert vars(native).keys() == {"_owner"}
    plan = [{"step": "　第一项 ", "status": "pending"}, {"step": "second", "status": "in_progress"}]
    assert native.upsert(plan) == legacy.upsert(plan)
    with ThreadPoolExecutor(max_workers=2) as workers:
        assert workers.submit(native.check, " 第一项 ").result() == legacy.check(" 第一项 ")
        assert workers.submit(native.show).result() == legacy.show()
    before = native.show()
    for invalid in ([], [{"step": "duplicate"}, {"step": " duplicate "}], [{"step": "a", "status": " "}]):
        with pytest.raises(ValueError):
            native.upsert(invalid)
        assert native.show() == before

    state = ChecklistRuntimeStatePort(native)
    payload = state.snapshot_state()
    assert payload == ChecklistRuntimeStatePort(legacy).snapshot_state()
    for bad in ({"plan": []}, {"plan": False}, {"plan": [{"step": "a", "status": True}]},
                {"plan": [{"step": "a", "status": "pending", "extra": 1}]}):
        with pytest.raises(ValueError):
            state.prepare_restore_state(bad)
        assert native.show() == before
    prepared = state.prepare_restore_state(payload)
    native.clear()
    state.install_prepared_state(prepared)
    assert native.show() == before
    with pytest.raises(RuntimeError, match="already consumed"):
        state.install_prepared_state(prepared)
    assert native.show() == before
    assert native.check("second") == legacy.check("second")
    assert native.show() is None


def test_checklist_plugin_factory_is_selected_once(native_module, tmp_path, monkeypatch):
    seen = []
    monkeypatch.setattr(plugin_runtime, "register_with_core", lambda context, service: seen.append(service) or service)
    factory = native_checklist_factory(native_module)
    plugin = plugin_runtime.build_plugin(PluginBuildContext(tmp_path, services={"checklist_state_factory": factory}))
    first = plugin.start(SimpleNamespace(context=object()))
    second = plugin.start(SimpleNamespace(context=object()))
    assert isinstance(first, NativeChecklistService) and isinstance(second, NativeChecklistService)
    first.upsert([{"step": "private note"}])
    assert second.show() is None
    assert seen == [first, second]
    with pytest.raises(RuntimeError, match="unavailable"):
        native_checklist_factory(object())


def test_existing_checklist_plugin_registers_native_state_port(native_module, tmp_path):
    from tests.core_factory import build_core

    core = build_core()
    plugin = plugin_runtime.build_plugin(PluginBuildContext(
        tmp_path, services={"checklist_state_factory": native_checklist_factory(native_module)}
    ))
    handle = plugin.start(SimpleNamespace(context=core.context))
    service = handle.ports["checklist"]
    assert isinstance(service, NativeChecklistService)
    assert core.context.module_registry.modules["checklist"] is handle
    service.upsert([{"step": "private note", "status": "pending"}])
    port = handle.runtime_state_port
    payload = port.snapshot_state()
    assert payload == {"plan": [{"step": "private note", "status": "pending"}]}
    prepared = port.prepare_restore_state(payload)
    port.reset_state("private fixture")
    assert service.show() is None
    port.install_prepared_state(prepared)
    assert port.snapshot_state() == payload


def test_installed_cursor_is_generation_local(monkeypatch, tmp_path):
    import os
    import sys
    from pathlib import Path
    # Take both facades from the same import generation after the plugin
    # reload tests. Snapshot dataclasses from distinct images cannot compare.
    from pal.checklist.native_service import NativeChecklistCursor
    from pal.checklist.service import ChecklistService
    from pal.plugins_builtin.checklist.native_tools import _cursor

    monkeypatch.setattr(sys, "_pal_language_image", str(tmp_path / "host.so"), raising=False)
    with pytest.raises(ImportError, match="Checklist image"):
        _cursor()
    if prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX"):
        root = Path(prefix) / "lib/pal-native"
    elif build := os.environ.get("PAL_NATIVE_MODEL_BUILD"):
        root = Path(build)
    else:
        pytest.skip("requires native Checklist image")
    monkeypatch.setattr(sys, "_pal_language_image", str(root.absolute() / "libpal_native_python_channel_image.so"))
    first = _cursor()
    assert isinstance(first, NativeChecklistCursor)
    assert not hasattr(first._owner, "install")
    legacy = ChecklistService()
    plan = [{"step": "　第一项 "}, {"step": "second", "status": "in_progress"}]
    assert first.upsert(plan) == legacy.upsert(plan)
    with ThreadPoolExecutor(max_workers=2) as pool:
        assert pool.submit(first.check, "第一项").result() == legacy.check("第一项")
        assert pool.submit(first.show).result() == legacy.show()
    with pytest.raises(ValueError):
        first.upsert([{"step": "bad"}, {"step": " bad "}])
    assert first.show() == legacy.show()
    second = _cursor()
    assert second.show() is None
    assert first.check("second") == legacy.check("second")
    assert first.show() is None
    assert not first.clear()
