"""Manager-owned web services, without a role or workflow memory dependency."""
from __future__ import annotations

import asyncio
from collections.abc import Awaitable, Callable
from contextlib import ExitStack
from dataclasses import dataclass, field
from pathlib import Path

from pal.core.contracts import CoreRuntimeState
from pal.core.main_context import MainContext
from pal.core.module_lifecycle import ModuleLifecycle
from pal.execution import register_with_core as register_execution
from pal.execution.backend import build_execution_runtime
from pal.foundation import PalV2Database
from pal.foundation.workers import join_owned_task
from pal.llm import RuntimeSettingRepository
from pal.web_fetch import BrowserServiceManager, WebFetchService, register_with_core as register_fetch
from pal.web_search import WebSearchProviderRepository, WebSearchService, register_with_core as register_search
from pal.wizard.runtime import ALL_MODELS


def close_registered_modules(context: MainContext) -> None:
    with ExitStack() as cleanup:
        for module_id, handle in context.module_registry.modules.items():
            if module_id != "execution" and handle.shutdown_sync is not None:
                cleanup.callback(handle.shutdown_sync)


class _HostWebCleanup:
    def __init__(self, *, context: MainContext, database: PalV2Database) -> None:
        self.context = context
        self._task: asyncio.Task[None] | None = None
        self._pending: dict[str, tuple[Callable[[], None] | None, Callable[[], Awaitable[None]] | None]] = {}
        for name, handle in context.module_registry.modules.items():
            self._pending[f"module:{name}"] = (handle.shutdown_sync, handle.shutdown_async)
        self._pending["database"] = (database.close, None)

    async def close(self) -> None:
        if (
            self._task is None
            or (self._task.done() and (self._task.cancelled() or self._task.exception() is not None))
        ):
            self._task = asyncio.create_task(self._close(), name="bunshin-host-web-close")
        await join_owned_task(self._task)

    async def _close(self) -> None:
        async with self.context.execution_runtime.lifecycle_gate.write_async():
            failures: list[Exception] = []
            for name, (sync, asynchronous) in tuple(self._pending.items()):
                try:
                    if asynchronous is not None:
                        await asynchronous()
                    elif sync is not None:
                        sync()
                except Exception as exc:
                    failures.append(exc)
                else:
                    self._pending.pop(name)
            if failures:
                raise ExceptionGroup("bunshin host web shutdown failed", failures)


@dataclass
class HostWebRuntime:
    context: MainContext
    database: PalV2Database
    _closer: _HostWebCleanup | None = field(default=None, init=False, repr=False)

    @property
    def execution_runtime(self):
        return self.context.execution_runtime

    async def close(self) -> None:
        if self._closer is None:
            self._closer = _HostWebCleanup(context=self.context, database=self.database)
        await self._closer.close()


def build_host_web_runtime(runtime_root: Path) -> HostWebRuntime:
    with ExitStack() as cleanup:
        database = PalV2Database(runtime_root / "pal.sqlite3")
        cleanup.callback(database.close)
        database.initialize(ALL_MODELS)
        context = MainContext(execution_runtime=build_execution_runtime())
        cleanup.callback(context.execution_runtime.shutdown)
        cleanup.callback(close_registered_modules, context)
        context.execution_runtime.configure_runtime_root(runtime_root)
        register_execution(context)
        register_search(
            context,
            WebSearchService(
                repository=WebSearchProviderRepository(),
                settings_repository=RuntimeSettingRepository(),
            ),
        )
        register_fetch(
            context,
            WebFetchService(browser_manager=BrowserServiceManager(runtime_root=runtime_root)),
        )
        lifecycle = ModuleLifecycle(context, CoreRuntimeState())
        for module_id in ("execution", "web_search", "web_fetch"):
            lifecycle.publish_module_capabilities(module_id)
        cleanup.pop_all()
        return HostWebRuntime(context, database)
