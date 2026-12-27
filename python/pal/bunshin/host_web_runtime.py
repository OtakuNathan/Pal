"""Manager-owned web services, without a role or workflow memory dependency."""
from __future__ import annotations

import asyncio
import logging
from collections.abc import Awaitable, Callable
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from dataclasses import dataclass, field
from pathlib import Path

from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.bound_worker import run_bound_worker
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.contracts import CapabilityCall, CapabilityResult
from pal.execution.tool_semantics import DIRECT_EXTERNAL_READ
from pal.foundation import PalV2Database
from pal.foundation.lifecycle_gate import WriterPreferredRWGate
from pal.foundation.workers import join_owned_task
from pal.llm.models import PalRuntimeSettingModel
from pal.llm.repository import RuntimeSettingRepository
from pal.shared import BoundCapabilityAction, SINGLETON_TARGET
from pal.web_fetch.capabilities import WebFetchIntrospectionProvider
from pal.web_fetch.browser_service import BrowserServiceManager
from pal.web_fetch.service import WebFetchService
from pal.web_search.capabilities import WebSearchIntrospectionProvider
from pal.web_search.models import WebSearchProviderModel
from pal.web_search.repository import WebSearchProviderRepository
from pal.web_search.service import WebSearchService


_LOGGER = logging.getLogger(__name__)


def _bind_read(
    provider: WebSearchIntrospectionProvider | WebFetchIntrospectionProvider,
    alias: str, canonical: str,
) -> BoundCapabilityAction:
    subtree = compile_provider_subtree(
        provider, module_id=provider.module_id, lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
    )
    matches = [action for action in subtree.bound_actions if alias in action.descriptor.aliases]
    if len(matches) != 1:
        raise RuntimeError(f"host web broker capability is unavailable: {alias}")
    action = matches[0]
    if (action.canonical_path != canonical or action.target_id != SINGLETON_TARGET
            or action.descriptor.InputModel is None or action.async_callable is not None
            or action.descriptor.execution != DIRECT_EXTERNAL_READ(is_parallel_safe=False)):
        raise RuntimeError(f"host web broker contract changed: {alias}")
    return action


class _HostWebCleanup:
    def __init__(self, owner: HostWebRuntime) -> None:
        self._gate = owner.gate
        self._task: asyncio.Task[None] | None = None
        self._pending: dict[str, tuple[Callable[[], None] | None, Callable[[], Awaitable[None]] | None]] = {
            "workers": (owner.workers.shutdown, None),
            "web_fetch": (None, owner.fetch.shutdown_async),
            "database": (owner.database.close, None),
        }

    async def close(self) -> None:
        if (
            self._task is None
            or (self._task.done() and (self._task.cancelled() or self._task.exception() is not None))
        ):
            self._task = asyncio.create_task(self._close(), name="bunshin-host-web-close")
        await join_owned_task(self._task)

    async def _close(self) -> None:
        async with self._gate.write_async():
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
    """Fixed broker routes. No general tool registry or model-callable dispatch."""
    database: PalV2Database
    search: WebSearchService
    fetch: WebFetchService
    workers: ThreadPoolExecutor
    _routes: dict[str, BoundCapabilityAction]
    gate: WriterPreferredRWGate = field(default_factory=WriterPreferredRWGate, init=False, repr=False)
    _closer: _HostWebCleanup | None = field(default=None, init=False, repr=False)

    async def invoke(self, alias: str, call: CapabilityCall) -> CapabilityResult:
        async with self.gate.read_async():
            if self._closer is not None:
                raise RuntimeError("host web broker is closing")
            if not call.meta.get("broker_run_id"):
                raise ValueError("missing web broker run scope")
            action = self._routes.get(alias)
            if action is None or action.canonical_path != call.name or not action.admission.live:
                raise RuntimeError(f"host web broker capability is unavailable: {alias}")
            model = action.descriptor.InputModel
            if model is None:
                raise RuntimeError(f"host web broker has no input contract: {alias}")
            validated = model.model_validate(call.args, strict=True)
            checked = CapabilityCall(name=call.name, args=validated.model_dump(mode="python", exclude_none=True),
                                     meta=call.meta)
            result = await run_bound_worker(self.workers, action, checked, _LOGGER)
            if not isinstance(result, CapabilityResult):
                raise TypeError(f"host web broker returned an invalid result: {alias}")
            return result

    async def close(self) -> None:
        if self._closer is None:
            self._closer = _HostWebCleanup(self)
        await self._closer.close()


def build_host_web_runtime(runtime_root: Path) -> HostWebRuntime:
    with ExitStack() as cleanup:
        database = PalV2Database(runtime_root / "pal.sqlite3")
        cleanup.callback(database.close)
        database.initialize((WebSearchProviderModel, PalRuntimeSettingModel))
        search = WebSearchService(repository=WebSearchProviderRepository(), settings_repository=RuntimeSettingRepository())
        fetch = WebFetchService(browser_manager=BrowserServiceManager(runtime_root=runtime_root))
        cleanup.callback(fetch.shutdown_sync)
        routes = {
            "search_web": _bind_read(WebSearchIntrospectionProvider(service=search), "search_web", "op_web_search"),
            "read_browser_page": _bind_read(WebFetchIntrospectionProvider(service=fetch), "read_browser_page", "op_browser_read"),
        }
        workers = ThreadPoolExecutor(max_workers=4, thread_name_prefix="pal-web-broker")
        cleanup.callback(workers.shutdown)
        owner = HostWebRuntime(database, search, fetch, workers, routes)
        cleanup.pop_all()
        return owner
