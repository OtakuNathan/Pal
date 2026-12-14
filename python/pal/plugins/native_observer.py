"""Event-only RAII bundles attached through the resident's plugin generation."""
from __future__ import annotations

import asyncio
from collections.abc import Callable
import inspect
import logging
import os
from pathlib import Path
import tomllib
from typing import Any

from pal.core.core_events import CoreEventBus, RUNTIME_SNAPSHOT
from pal.core.module_registry import ModuleHandle
from pal.plugins.contracts import PluginBuildContext
from pal.plugins.lifecycle import Cleanup, EventSubscriptions
from pal.plugins.native_imports import observer_imports
from pal.shared.native_observations import Subscription, subscribe_core_events


class ObservationScope(EventSubscriptions):
    """A single private attachment. No model, execution or control authority."""

    def __init__(self, root: Path, plugin_id: str, entrypoint: str, version: str, dependencies: tuple[str, ...]):
        self.runtime_root = root
        self.plugin_id = plugin_id
        self.entrypoint = entrypoint
        self.version = version
        self.dependencies = dependencies
        self.context = self.core_context = self
        self.core_event_bus = self.turn_event_bus = CoreEventBus()
        self.port_registry: dict[str, Any] = {}
        self.handle: ModuleHandle | None = None
        self._cleanups: list[Cleanup] = []
        self._core_subscriptions: list[Any] = []
        self._link: Subscription | None = None
        self._ready = False
        self._instance: Any = None
        self.receivers: Callable | None = None

    @property
    def published(self) -> bool:
        return self._ready

    def register_module(self, handle: ModuleHandle) -> None:
        if self.handle is not None and self.handle is not handle:
            raise ValueError("observer already registered")
        self.handle = handle

    def register(self, scope, *, name, emotions, receivers) -> None:
        if scope is not self or name != self.plugin_id or self.receivers is not None or not callable(receivers):
            raise ValueError("invalid observer renderer")
        self.receivers = receivers

    def defer(self, cleanup: Cleanup) -> Cleanup:
        if not callable(cleanup):
            raise TypeError("observer cleanup must be callable")
        self._cleanups.append(cleanup)
        return cleanup

    def prepare(self) -> None:
        if "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN" in os.environ:
            raise ValueError("observer requires the resident host")
        directory = self.runtime_root / "plugins" / "community" / self.plugin_id
        manifest = directory / "plugin.toml"
        if (directory.resolve(strict=True) != directory or manifest.is_symlink()
                or any(path.is_symlink() for path in directory.glob("*.py"))):
            raise ValueError("invalid observer directory")
        with manifest.open("rb") as stream:
            record = tomllib.load(stream)
        ports = record.get("requires_ports", [])
        if (record.get("plugin_id") != self.plugin_id or record.get("module_id") != self.plugin_id
                or record.get("entrypoint") != self.entrypoint or record.get("version") != self.version
                or record.get("lifecycle_protocol") != "raii.v1"
                or record.get("requires_plugins", []) != list(self.dependencies)
                or ports not in ([], ["emotion:emotion"]) or (ports and "emotion" not in self.dependencies)):
            raise ValueError("observer declaration mismatch")
        if ports:
            self.port_registry["emotion:emotion"] = self
        with observer_imports(directory, self.entrypoint) as module:
            self._instance = module.build_plugin(context=PluginBuildContext(self.runtime_root, plugin_dir=directory))
            if self._instance.plugin_id != self.plugin_id or self._instance.version != self.version:
                raise ValueError("observer identity mismatch")
            result = self._instance.start(self)
            if inspect.iscoroutine(result):
                result.close()
                raise TypeError("observer start must complete registration synchronously")
            if result is not None:
                self.register_module(result)
            if self.handle is not None and (not isinstance(self.handle, ModuleHandle)
                                            or self.handle.module_id != self.plugin_id or not self.handle.detachable):
                raise ValueError("invalid observer module")
            if self.receivers is not None and not ports:
                raise ValueError("undeclared renderer")

    def publish(self, loop: asyncio.AbstractEventLoop) -> None:
        if self._link is None:
            self._link = subscribe_core_events(
                self.runtime_root, self._receive, loop=loop,
                state_handler=self.core_event_bus.restore_snapshot,
            )

    def _receive(self, topic: str, event: dict[str, Any]) -> None:
        if not self._ready:
            if topic == RUNTIME_SNAPSHOT:
                # Direct listeners are already installed. Mailboxes get their
                # initial snapshot separately during activation below.
                self.core_event_bus.emit(topic, event)
            self._ready = True
            self.publish_core_subscriptions()
            if topic == RUNTIME_SNAPSHOT:
                return
        if topic == RUNTIME_SNAPSHOT:
            for mailbox in self._core_subscriptions:
                mailbox.resync()
        self.core_event_bus.emit(topic, event)

    async def __call__(self) -> None:
        if self._link is not None:
            self._link.close()
            self._link = None
        self._ready = False
        for mailbox in self._core_subscriptions:
            mailbox.close()
        failures = []
        shutdown = None
        if isinstance(self.handle, ModuleHandle):
            shutdown = self.handle.shutdown_async or self.handle.shutdown_sync
        for cleanup in [*reversed(self._cleanups), *([shutdown] if shutdown else [])]:
            try:
                value = cleanup()
                if inspect.isawaitable(value):
                    await value
            except (Exception, asyncio.CancelledError) as error:
                failures.append(cleanup)
                logging.getLogger(__name__).error("Observer %s cleanup failed (%s)", self.plugin_id, type(error).__name__)
        self._cleanups = list(reversed(failures))
        self.handle = None
        if failures:
            raise RuntimeError("observer cleanup incomplete")
        self._instance = None
