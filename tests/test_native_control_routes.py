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
    owner = native_module.HumanControlRoutes(1)
    declarations = ((0, "hello", 1), (0, "hi", 1), (1, "hello", 2), (2, "hello", 3))
    code, revision, first = owner.install(("a", declarations))
    assert (code, revision) == (0, 1)
    assert owner.resolve((0, "hi")) == (0, first, 1)
    assert owner.resolve((1, "hello")) == (0, first, 2)
    assert owner.resolve((2, "hello")) == (0, first, 3)
    assert owner.matches((0, "hello", first, 1))
    assert owner.install(("b", ((0, "new", 1), (2, "hello", 2)))) == (10, 1, 0)
    assert owner.resolve((0, "new")) == (9, 0, 0)
    assert owner.install(("b", ((1, "control.command.run", 1),))) == (1, 1, 0)
    assert owner.withdraw(first) == (0, 2, first)
    code, revision, second = owner.install(("a", declarations))
    assert (code, revision) == (0, 3) and second != first
    assert owner.withdraw(first) == (9, 3, 0)
    assert not owner.matches((0, "hello", first, 1))
    assert owner.matches((0, "hello", second, 1))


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
