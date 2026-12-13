"""Native human route membership, collision rollback and exact mount receipts."""
from __future__ import annotations

import asyncio

import pytest

from pal.control.contracts import ControlAction, ControlCommandSpec, ControlEvent, ControlInteractionSpec
from pal.control.native_lexer import NativeCommandLexer
from pal.control.native_routes import ControlRouteKind, NativeControlRoutes, NativeCommandRegistry
from pal.control.service import ControlPlane
from pal.core.control_action_registry import ControlActionSpec
from pal.core.main_context import MainContext
from pal.core.module_registry import ModuleHandle
from pal.execution.backend import build_execution_runtime
from pal.shared import EventKind, SourceKind
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_control_route_contribution_atomicity_and_exact_withdrawal(native_module):
    owner = native_module.HumanControlRoutes(2)
    assert owner.command_catalogue() == (0, 0, ())
    assert owner.status() == (0, 0, 0, ())
    assert native_module.HumanControlRoutes(999).command_catalogue() == (1, 0, ())
    declarations = ((0, "hello", 1), (0, "hi", 1), (1, "hello", 2), (2, "hello", 3))
    code, revision, first = owner.install(("a", declarations))
    assert (code, revision) == (0, 1)
    assert owner.resolve((0, "hi")) == (0, first, 1)
    assert owner.resolve((1, "hello")) == (0, first, 2)
    assert owner.resolve((2, "hello")) == (0, first, 3)
    assert owner.matches((0, "hello", first, 1))
    first_catalogue = (0, 1, (("hello", ("hi",), first, 1),))
    assert owner.command_catalogue() == first_catalogue
    assert owner.status() == (0, 1, 1, ("hello",))
    assert owner.install(("b", ((0, "new", 1), (2, "hello", 2)))) == (10, 1, 0)
    assert owner.resolve((0, "new")) == (9, 0, 0)
    assert owner.install(("b", ((1, "control.command.run", 1),))) == (1, 1, 0)
    assert owner.command_catalogue() == first_catalogue
    assert owner.status() == (0, 1, 1, ("hello",))
    assert owner.withdraw(first) == (0, 2, first)
    assert owner.command_catalogue() == (0, 2, ())
    assert owner.status() == (0, 2, 0, ())
    code, revision, second = owner.install(("a", declarations))
    assert (code, revision) == (0, 3) and second != first
    assert owner.withdraw(first) == (9, 3, 0)
    assert not owner.matches((0, "hello", first, 1))
    assert owner.matches((0, "hello", second, 1))
    assert owner.command_catalogue() == (0, 3, (("hello", ("hi",), second, 1),))


def test_native_command_catalogue_uses_only_published_routes(native_module):
    owner = NativeControlRoutes(native_module)
    registry = NativeCommandRegistry(owner, NativeCommandLexer(native_module))

    def no_dispatch(_):
        pytest.fail("catalogue observation must not call a parser")

    first = owner.install("one", (
        ControlCommandSpec("zeta", no_dispatch, aliases=("z", "zee"), description="Zeta", show_in_panel=True),
        ControlCommandSpec("hidden", no_dispatch),
    ), (), {})
    second = owner.install("two", (
        ControlCommandSpec("alpha", no_dispatch, aliases=("a",), description="Alpha", show_in_panel=True),
    ), (), {})
    assert first is not None and second is not None
    assert tuple(registry.commands) == ("zeta", "hidden", "alpha")
    assert registry.aliases == {"z": "zeta", "zee": "zeta", "a": "alpha"}
    assert registry.configuration_status().as_configuration() == {
        "command_count": 3, "alias_count": 3, "commands": ["alpha", "hidden", "zeta"], "source": "resident_control_registry"}
    assert [spec.name for spec in registry.list_panel_commands()] == ["zeta", "alpha"]
    assert registry.commands["zeta"].usage == "/zeta"
    with pytest.raises(ValueError):
        owner.install("conflicting", (ControlCommandSpec("z", no_dispatch),), (), {})
    assert tuple(registry.commands) == ("zeta", "hidden", "alpha")
    owner.withdraw(first)
    assert tuple(registry.commands) == ("alpha",)
    replacement = owner.install("one", (
        ControlCommandSpec("zeta", no_dispatch, description="Replacement", show_in_panel=True),
    ), (), {})
    assert replacement is not None and replacement != first
    assert [(spec.name, spec.description) for spec in registry.list_panel_commands()] == [
        ("alpha", "Alpha"), ("zeta", "Replacement"),
    ]
    assert registry.aliases == {"a": "alpha"}
    assert registry.configuration_status().commands == ("alpha", "zeta")
    assert registry.configuration_status().alias_count == 1
    owner.withdraw(replacement)
    owner.withdraw(second)
    assert not registry.commands and not registry.aliases


def test_native_catalogue_refuses_facade_generation_divergence(native_module):
    owner = NativeControlRoutes(native_module)
    mount = owner.install("one", (ControlCommandSpec("panel", lambda _: None),), (), {})
    assert mount is not None
    assert len(owner.commands()) == 1
    # Fault injection: simulate a lost withdrawal notification to the local
    # callback facade. The stale payload must not be displayed as current.
    assert owner._owner.withdraw(mount) == (0, 2, mount)
    with pytest.raises(RuntimeError, match="catalogue unavailable"):
        owner.commands()
    with pytest.raises(RuntimeError, match="catalogue unavailable"):
        owner.configuration_status()


def test_native_control_action_cannot_enter_replacement_after_parser_queued(native_module):
    owner = NativeControlRoutes(native_module)
    context = MainContext(execution_runtime=build_execution_runtime(), native_control_routes=owner)
    context.control_action_registry.native_routes = owner
    lexer = NativeCommandLexer(native_module)
    plane = ControlPlane(registry=NativeCommandRegistry(owner, lexer), lexer=lexer)
    context.install_command_router(plane)
    invoked = []

    def contribution(label):
        def parse_command(invocation):
            return ControlAction("trial.action", "control", args={"value": invocation.argv})
        def parse_interaction(_result):
            return ControlAction("trial.action", "control")
        async def handler(action):
            invoked.append((label, action.args))
        return ModuleHandle(
            module_id="trial", tier="detachable", detachable=True,
            control_commands=(ControlCommandSpec("trial", parse_command, aliases=("alias",)),),
            control_interactions=(ControlInteractionSpec("trial.button", parse_interaction),),
            control_action_handlers={"trial.action": ControlActionSpec(handler)},
        )

    async def run():
        event = ControlEvent(EventKind.SLASH_COMMAND, SourceKind.CHANNEL, {"text": "/alias x"})
        first = contribution("first")
        context.register_module(first)
        assert owner.resolve(ControlRouteKind.COMMAND, "alias") is not None
        assert context.control_action_registry.handlers == {}
        view = plane.registry.commands
        view.clear()
        assert plane.registry.resolve("trial") is not None
        parsed = plane.parse_event(event)
        assert parsed is not None
        old = plane.pin_action(parsed)
        assert old.native_action_binding is not None
        context.unregister_module(first)
        second = contribution("second")
        context.register_module(second)
        try:
            assert not await context.control_action_registry.handle(old)
            assert invoked == []
            parsed = plane.parse_event(event)
            assert parsed is not None
            current = plane.pin_action(parsed)
            assert current.native_action_binding != old.native_action_binding
            assert await context.control_action_registry.handle(current)
            assert invoked == [("second", {"value": ("x",)})]
        finally:
            context.unregister_module(second)
        assert owner.resolve(ControlRouteKind.ACTION, "trial.action") is None

    asyncio.run(run())


def test_native_panel_text_and_menu_match_independent_legacy_projection(native_module):
    import random
    from pal.control.interactions import build_control_catalog_payload

    owner = NativeControlRoutes(native_module)
    lexer = NativeCommandLexer(native_module)
    native = ControlPlane(registry=NativeCommandRegistry(owner, lexer), lexer=lexer)
    legacy = ControlPlane()

    def no_dispatch(_):
        pytest.fail("display must not invoke a parser")

    assert native.render_panel_text() == legacy.render_panel_text()
    assert build_control_catalog_payload(native) == build_control_catalog_payload(legacy)
    rng = random.Random(2468)
    alphabet = " abc\0\t\n\r\u00a0\u2003\u3000中文✨`*_~#+-.!|=\\[]<>&$"
    mounts = []
    for i in range(60):
        name = f"display_{i}"
        usage = rng.choice(("", f"/{name} [value]", "".join(rng.choices(alphabet, k=20))))
        desc = "description" + "".join(rng.choices(alphabet, k=30))
        spec = ControlCommandSpec(name, no_dispatch, aliases=(f"alias_{i}",),
                                  usage=usage, description=desc, show_in_panel=i % 3 != 0)
        lease = legacy.install_commands(name, (spec,))
        mount = owner.install(name, (spec,), (), {})
        assert mount is not None
        mounts.append((mount, lease))
        assert native.render_panel_text() == legacy.render_panel_text()
        assert build_control_catalog_payload(native) == build_control_catalog_payload(legacy)
    rng.shuffle(mounts)
    for mount, lease in mounts:
        owner.withdraw(mount)
        lease.close()
        assert native.render_panel_text() == legacy.render_panel_text()
        assert build_control_catalog_payload(native) == build_control_catalog_payload(legacy)


def test_native_panel_refuses_stale_catalogue(native_module):
    owner = NativeControlRoutes(native_module)
    lexer = NativeCommandLexer(native_module)
    plane = ControlPlane(registry=NativeCommandRegistry(owner, lexer), lexer=lexer)
    mount = owner.install("test", (ControlCommandSpec("panel", lambda _: None),), (), {})
    assert mount is not None
    owner._owner.withdraw(mount)
    with pytest.raises(RuntimeError, match="catalogue unavailable"):
        plane.render_panel_text()
    with pytest.raises(RuntimeError, match="catalogue unavailable"):
        plane.catalog_payload()


def test_actual_native_bootstrap_uses_native_panel_projection(native_module, tmp_path, monkeypatch):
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
            plane = handle.core.context.require_port("control:control")
            assert isinstance(plane.registry, NativeCommandRegistry)
            from pal.control.contracts import InteractionResult
            import pal.control.service as control_service
            with monkeypatch.context() as scoped:
                scoped.setattr(control_service, "_action_from_payload",
                               lambda *a, **kw: pytest.fail("actual native ControlPlane used portable button grammar"))
                result = plane.handle_interaction(InteractionResult("fixture-id", "fixture", "control.action.dispatch",
                    {"action_kind": " fixture.observe ", "args": {"wide": 2**130}}))
                assert result is not None and result.action_kind == "fixture.observe" and result.target_scope == "control"
                assert result.args == {"wide": 2**130, "interaction_origin": "button", "interaction_id": "fixture-id", "interaction_kind": "fixture"}
                assert result.native_action_binding is None and not result.trusted_actor
            spec = ControlCommandSpec("fixture_panel", lambda _: pytest.fail("display invoked parser"),
                                      aliases=("fp",), description="Entry [native]", show_in_panel=True)
            candidate = ModuleHandle("fixture-panel", "fixture", control_commands=(spec,))
            handle.core.context.register_module(candidate)
            # If the Python presentation implementation is accidentally used,
            # fail rather than letting the native differential pass incidentally.
            import pal.control.service as control_service
            monkeypatch.setattr(control_service, "markdown_literal",
                                lambda _: pytest.fail("native panel used legacy rendering"))
            assert "**/fixture\\_panel** — Entry &#91;native&#93;" in plane.render_panel_text()
            assert {"command": "fixture_panel", "description": "Entry [native]"} in plane.catalog_payload()["commands"]
            expected = {"command_count": len(plane.registry.commands), "alias_count": len(plane.registry.aliases),
                        "commands": sorted(plane.registry.commands), "source": "resident_control_registry"}
            owner_id, inspect = handle.core.context.configuration_operations["control.inspect"]
            assert owner_id == "control"
            with monkeypatch.context() as scoped:
                scoped.setattr(plane.registry.native_routes, "commands",
                               lambda: pytest.fail("control inspection materialized callback payloads"))
                assert await inspect({}) == {"status": "ok", "activation": "live", "state": expected}
                with pytest.raises(ValueError, match="takes no arguments"):
                    await inspect({"name": "fixture_panel"})
            assert handle.core.context.unregister_module(candidate)
            assert "fixture\\_panel" not in plane.render_panel_text()
            assert not any(row["command"] == "fixture_panel" for row in plane.catalog_payload()["commands"])
            after = (await inspect({}))["state"]
            assert "fixture_panel" not in after["commands"]
            assert after["command_count"] == expected["command_count"] - 1
            assert after["alias_count"] == expected["alias_count"] - 1
        finally:
            await handle.stop_async()

    asyncio.run(run())


def test_native_registry_status_matches_portable_generation_sequence(native_module):
    import random
    from pal.control.service import ControlCommandRegistry

    rng = random.Random(20261208)
    portable = ControlCommandRegistry()
    native = NativeControlRoutes(native_module)
    active = []
    def no_dispatch(_):
        pytest.fail("read-only configuration snapshot invoked a handler")
    for index in range(400):
        if active and rng.randrange(3) == 0:
            mount, names = active.pop(rng.randrange(len(active)))
            native.withdraw(mount)
            for name in names:
                portable.unregister(name)
        else:
            specs = tuple(ControlCommandSpec(
                f"cmd_{index}_{item}", no_dispatch,
                aliases=tuple(f"alias_{index}_{item}_{alias}" for alias in range(rng.randrange(4))),
            ) for item in range(rng.randrange(1, 5)))
            mount = native.install(f"owner-{index}", specs, (), {})
            assert mount is not None
            for spec in specs:
                portable.register(spec)
            active.append((mount, tuple(spec.name for spec in specs)))
        assert native.configuration_status() == portable.configuration_status()
    for mount, names in active:
        native.withdraw(mount)
        for name in names:
            portable.unregister(name)
    assert native.configuration_status() == portable.configuration_status()
