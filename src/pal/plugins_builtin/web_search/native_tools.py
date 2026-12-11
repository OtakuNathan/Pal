"""Native tool facet provider for the web search module.

The module owns its data: its provider rows and the active selection are read
from the runtime root's database over a read-only connection. A query goes to
the configured provider over the network from the facet's worker lane, with
the module's own timeouts, and through its fallback order.

``search_web`` is an external read. Nothing of it is held: a read has no
delivery. Its result is settled by the record's own rules like any other,
which say what a failed read was and whether it may be repeated.
"""
from __future__ import annotations

from collections.abc import Callable, Mapping
from pathlib import Path

from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetToolDescriptor, FacetToolHandler, FacetToolSession
from pal.foundation import PalV2Database
from pal.llm.models import PalRuntimeSettingModel
from pal.llm.repository import RuntimeSettingRepository
from pal.plugins_builtin.native_tool_support import NativeToolMountError, mount_native_tool_provider
from pal.web_search.capabilities import WebSearchIntrospectionProvider
from pal.web_search.contracts import WebSearchProviderPort
from pal.web_search.models import WebSearchProviderModel
from pal.web_search.repository import WebSearchProviderRepository
from pal.web_search.service import WebSearchService


NATIVE_WEB_SEARCH_ALIASES = ("inspect_web_search", "search_web")

# Where a query goes for each provider kind: the module's own runtimes, unless a
# root's provider module names others. A fixture names a loopback one.
provider_ports: Callable[[], Mapping[str, WebSearchProviderPort]] | None = None


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    """Mount the web search module's lookup and query for one runtime root."""
    database = PalV2Database(Path(runtime_root) / "pal.sqlite3", read_only=True)
    try:
        database.initialize((WebSearchProviderModel, PalRuntimeSettingModel))
        # The table must be readable before anything is published.
        WebSearchProviderRepository().list_all()
    except BaseException as error:
        database.close()
        raise NativeToolMountError(f"web_search: its tables are not readable under {runtime_root}: {error}") from error
    try:
        service = WebSearchService(
            repository=WebSearchProviderRepository(), settings_repository=RuntimeSettingRepository(),
            providers=dict(provider_ports()) if provider_ports is not None else {},
        )
        session = mount_native_tool_provider(
            register, WebSearchIntrospectionProvider(service=service), module_id="web_search",
            lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True, actions=NATIVE_WEB_SEARCH_ALIASES,
        )
    except BaseException:
        database.close()
        raise

    def close() -> None:
        if session.close is not None:
            session.close()
        database.close()

    return FacetToolSession(close=close, search_records=session.search_records)
