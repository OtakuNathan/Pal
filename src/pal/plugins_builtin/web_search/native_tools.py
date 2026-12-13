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
from pal.plugins_builtin.native_tool_support import NativeToolMountError, mount_native_tool_provider
from pal.web_search.capabilities import WebSearchIntrospectionProvider
from pal.web_search.contracts import ACTIVE_WEB_SEARCH_PROVIDER_SETTING_KEY, WebSearchProviderPort
from pal.web_search.models import WebSearchProviderModel
from pal.web_search.repository import WebSearchProviderRepository
from pal.web_search.service import WebSearchService


NATIVE_WEB_SEARCH_ALIASES = ("inspect_web_search", "search_web")

# Where a query goes for each provider kind: the module's own runtimes, unless a
# root's provider module names others. A fixture names a loopback one.
provider_ports: Callable[[], Mapping[str, WebSearchProviderPort]] | None = None


PAL_TOOL_FACET_API = 2


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    """Mount the web search module's lookup and query for one runtime root."""
    owner = PalV2Database(Path(runtime_root) / "pal.sqlite3", read_only=True)
    try:
        class Provider(WebSearchProviderModel):
            class Meta:
                database = owner.peewee_db
                table_name = "web_search_providers"

        class Settings:
            def get(self, setting_key: str, /) -> str | None:
                if setting_key != ACTIVE_WEB_SEARCH_PROVIDER_SETTING_KEY:
                    raise ValueError("unknown web search setting")
                row = owner.peewee_db.execute_sql(
                    "SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?", (setting_key,),
                ).fetchone()
                return row[0] if row else None

            def set(self, setting_key: str, setting_value: str, /) -> None:
                raise PermissionError("web search facet settings are read-only")

        providers = WebSearchProviderRepository(model=Provider)
        settings = Settings()
        providers.list_all()
        settings.get(ACTIVE_WEB_SEARCH_PROVIDER_SETTING_KEY)
    except BaseException as error:
        owner.close()
        raise NativeToolMountError(f"web_search: its tables are not readable under {runtime_root}: {error}") from error
    try:
        service = WebSearchService(
            repository=providers, settings_repository=settings,
            providers=dict(provider_ports()) if provider_ports is not None else {},
        )
        session = mount_native_tool_provider(
            register, WebSearchIntrospectionProvider(service=service), module_id="web_search",
            lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True, actions=NATIVE_WEB_SEARCH_ALIASES,
        )
    except BaseException:
        owner.close()
        raise

    def close() -> None:
        try:
            if session.close is not None:
                session.close()
        finally:
            owner.close()

    return FacetToolSession(close=close, search_records=session.search_records)
