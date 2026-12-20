"""One observer's plugin-owned lifecycle, subscriptions and renderer publication."""
from __future__ import annotations

import asyncio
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

_log = logging.getLogger(__name__)


class ObserverScope(EventSubscriptions):
    """In-worker implementation of the raii.v1 observer scope contract."""

    def __init__(self, root: Path, plugin_id: str, entrypoint: str, version: str,
                 dependencies: tuple[str, ...], emotion_port: bool) -> None:
        self.runtime_root = root
        self.plugin_id = plugin_id
        self.entrypoint = entrypoint
        self.version = version
        self.dependencies = dependencies
        self.emotion_port = emotion_port
        self.context = self.core_context = self
        self.core_event_bus = self.turn_event_bus = CoreEventBus()
        self.port_registry: dict[str, Any] = {}
        self.handle: ModuleHandle | None = None
        self._cleanups: list[Cleanup] = []
        self._core_subscriptions: list[Any] = []
        self._ready = False
        self._instance: Any = None
        self.receivers: Any = None

    @property
    def published(self) -> bool:
        return self._ready

    def register_module(self, handle: ModuleHandle) -> None:
        if self.handle is not None and self.handle is not handle:
            raise ValueError("observer already registered")
        self.handle = handle

    def require_port(self, name: str) -> Any:
        return self.port_registry[name]

    def register(self, scope: Any, name: str, emotions: Any, receivers: Any) -> None:
        if scope is not self or name != self.plugin_id or self.receivers is not None or not callable(receivers):
            raise ValueError("invalid observer renderer")
        self.receivers = receivers

    def defer(self, cleanup: Cleanup) -> Cleanup:
        if not callable(cleanup):
            raise TypeError("observer cleanup must be callable")
        self._cleanups.append(cleanup)
        return cleanup

    def has_cleanup(self) -> bool:
        if self._cleanups or self._core_subscriptions:
            return True
        if isinstance(self.handle, ModuleHandle):
            return bool(self.handle.shutdown_async or self.handle.shutdown_sync)
        return False

    def prepare(self, directory: Path | None = None) -> None:
        if "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN" in os.environ:
            raise ValueError("observer requires the resident host")
        directory = directory or self.runtime_root / "plugins" / "community" / self.plugin_id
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
                or ports not in ([], ["emotion:emotion"]) or (ports and "emotion" not in self.dependencies)
                or bool(ports) != self.emotion_port):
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

    def receive(self, topic: str, event: dict[str, Any], state: dict[str, Any] | None) -> None:
        if topic == RUNTIME_SNAPSHOT:
            self.core_event_bus.restore_snapshot(event)
        elif state is not None:
            self.core_event_bus.restore_snapshot(state)
        if not self._ready:
            if topic == RUNTIME_SNAPSHOT:
                self.core_event_bus.emit(topic, event)
            self._ready = True
            self.publish_core_subscriptions()
            if topic == RUNTIME_SNAPSHOT:
                return
        if topic == RUNTIME_SNAPSHOT:
            for mailbox in self._core_subscriptions:
                mailbox.resync()
        self.core_event_bus.emit(topic, event)

    async def close(self) -> tuple[bool, str]:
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
                _log.error("Observer %s cleanup failed (%s)", self.plugin_id, type(error).__name__)
        self._cleanups = list(reversed(failures))
        self.handle = None
        self._instance = None
        if failures:
            return False, "observer cleanup incomplete"
        return True, ""
