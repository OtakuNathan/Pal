"""Indirect LSP tools. Only the installed resident may start a Manager."""
from collections.abc import Callable
from dataclasses import replace
from pathlib import Path
from typing import Any

from pal.skill.native_publication import publish_declarations
from pal.foundation.manager_process import manager_exit
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.contracts import CapabilityResult
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetToolSession
from pal.lsp.plugin import LspManagerPluginProvider
from pal.lsp.skills import lsp_declared_skills
from pal.plugins_builtin.native_service_guard import check_service_root, reclaim_manager_socket
from pal.plugins_builtin.native_tool_support import FacetRegister, NativeToolMountError, mount_native_tool_provider
from pal.shared import RuntimeStatus


_READS = (
    "inspect_lsp_status", "read_lsp_diagnostics", "read_lsp_hover", "find_lsp_symbol_locations",
    "find_lsp_references", "find_lsp_calls", "list_lsp_document_symbols", "search_lsp_workspace_symbols",
)


class _ResidentLsp(LspManagerPluginProvider):
    def start_manager(self) -> None:
        # This is the only admission point. Invocations on an old generation
        # must never acquire another process after its Manager has exited.
        super()._ensure_manager_started()
        if not self.client_only:
            self.last_health = self.client.rescan_sync()

    def _ensure_manager_started(self) -> None:
        if self.client_only:
            return super()._ensure_manager_started()
        status = self._process_status()
        if status is None or status[1] is not None:
            raise NativeToolMountError("lsp: Manager exited; reload the LSP plugin before retrying")
        health = self._validate_health(self.client.health_sync())
        if self._pid_from_health(health) != status[0] or health.get("shutdown_requested") is not False:
            raise NativeToolMountError("lsp: Manager ownership changed; inspect the LSP attachment before retrying")
        self.last_health = health

    def _request_or_error(self, method: str, params: dict[str, Any] | None = None, *, start_manager: bool = True) -> dict[str, Any]:
        return super()._request_or_error(method, params, start_manager=True)

    def _retire_existing_manager(self, health: dict[str, Any]) -> None:
        status = self._process_status()
        if status is None or status[1] is not None or self._pid_from_health(health) != status[0]:
            raise NativeToolMountError("lsp: endpoint belongs to another attachment")
        self._validate_health(health)
        process = self.process
        if process is None:
            raise NativeToolMountError("lsp: lost Manager handle")
        self.client.shutdown_sync()
        if process.wait(timeout=10) != 0:
            raise NativeToolMountError("lsp: Manager shutdown failed")

    def _cleanup_stale_endpoint(self) -> None:
        reclaim_manager_socket(self.runtime_root, "lsp", self.client.socket_path, self.client.port_path)

    def check_rescan(self, payload: dict[str, Any], *, startup: bool = False) -> None:
        self._validate_health(payload)
        status = self._process_status()
        # A bad server file must remain diagnosable through the healthy Manager.
        errors = payload.get("errors")
        if startup and payload.get("status") == "error" and isinstance(errors, list) and errors:
            self.last_error = "; ".join(map(str, errors))
        elif payload.get("status") != "ok" or errors != []:
            raise NativeToolMountError("lsp: invalid rescan result")
        if (status is None or status[1] is not None or self._pid_from_health(payload) != status[0]
                or payload.get("shutdown_requested") is not False):
            raise NativeToolMountError("lsp: unconfirmed rescan")

    def rescan_custody(self, result: CapabilityResult) -> None:
        # A completed rescan cannot be rolled back on conversation abort.
        if result.status == RuntimeStatus.OK:
            self.check_rescan(result.structured or {})


def _mount(register: FacetRegister, root: Path, *, owner: bool, enabling: bool = False) -> FacetToolSession:
    check_service_root(root, "lsp", enabling=enabling)
    provider = _ResidentLsp(root, client_only=not owner)
    session = mount_native_tool_provider(
        register, provider, module_id="lsp", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
        actions=(*_READS, "prepare_lsp_workspace", "rescan_lsp_servers") if owner else _READS,
        custody={"rescan_lsp_servers": provider.rescan_custody} if owner else {},
    )

    def close() -> None:
        try:
            if session.close:
                session.close()
        finally:
            if provider.process is not None:
                provider.stop_manager()

    try:
        if owner:
            provider._cleanup_stale_endpoint()
        provider.start_manager()
        if owner:
            provider.check_rescan(provider.last_health, startup=True)
        return replace(session, close=close, manager_pid=provider.process.pid if provider.process is not None else None,
                       manager_exit=manager_exit(provider.process), publication=publish_declarations(lsp_declared_skills()) if owner else None)
    except BaseException:
        close()
        raise


PAL_TOOL_FACET_API = 2


def register_native_tools(register: FacetRegister, runtime_root: Path,
                          set_approval_policy: Callable[[FacetApprovalPolicy], None]) -> FacetToolSession:
    return _mount(register, runtime_root, owner=False)


def register_service_native_tools(register: FacetRegister, runtime_root: Path,
                                  set_approval_policy: Callable[[FacetApprovalPolicy], None], *, enabling: bool = False) -> FacetToolSession:
    return _mount(register, runtime_root, owner=True, enabling=enabling)
