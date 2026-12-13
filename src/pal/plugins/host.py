from __future__ import annotations

from pal.plugins.contracts import PluginFactory

import asyncio
import importlib
import inspect
import sys
import tomllib
from pal.packages import installed_environment
from dataclasses import dataclass, field, replace
from pathlib import Path
from typing import TYPE_CHECKING, Any, Callable, Mapping, cast

from pal.core.lifecycle_owner import ModuleLifecycleOwnerResult, lifecycle_owner_not_found
from pal.core.module_registry import ModuleHandle
from pal.core.registration_state import RegistrationEvent, RegistrationPhase
from pal.plugins.contracts import (
    FirstPartyPluginBundle,
    PLUGIN_SOURCE_FIRST_PARTY,
    PLUGIN_SOURCE_THIRD_PARTY,
    PLUGIN_STATUS_ATTACHED,
    PLUGIN_STATUS_CLEANUP_FAILED,
    PLUGIN_STATUS_DETACHED,
    PLUGIN_STATUS_DISABLED,
    PLUGIN_STATUS_DISCOVERED,
    PLUGIN_STATUS_LOAD_FAILED,
    PLUGIN_STATUS_UNSUPPORTED,
    PLUGIN_LIFECYCLE_RAII_V1,
    PluginBuildContext,
    PluginManifest,
    PluginRecord,
)
from pal.plugins.lifecycle import PluginGeneration, PluginScope, _run_awaitable
from pal.plugins.repository import PluginBundleRepository
from pal.plugins.native_data import NativePluginData, NativePluginBundleRepository, NativePluginSettings, GraphNode
from pal.plugins.native_membership import NativePluginMembership, Rollback, MembershipKind
from pal.plugins.native_attach import NativeAttachCoordinator, AttachAction, AttachUpdate, Payload, callback_receipt
from pal.plugins.native_batch import NativeBatchCoordinator, BatchMode, BatchAction, BatchStep, Payload as BatchPayload, callback_receipt as batch_receipt
from pal.plugins.native_management import (NativeManagementCoordinator, ManagementMode, ManagementAction, ManagementResult,
                                           Source as ManagementSource, Payload as ManagementPayload)
from pal.plugins.native_retirement import (NativeRetirementCoordinator, RetirementAction, Member as RetirementMember,
                                           Result as RetirementResult, Payload as RetirementPayload)
from pal.plugins.native_publication import (NativePublicationCoordinator, PublicationAction,
                                            Result as PublicationResult, RecordState, Payload as PublicationPayload, bound_receipt)
from pal.plugins.native_scope_rollback import (NativeScopeRollbackCoordinator, RollbackAction,
                                               Result as ScopeRollbackResult, Payload as ScopeRollbackPayload, phase_receipt)
from pal.plugins.paths import _source_plugins_root
from pal.shared import RuntimeStatus
from pal.shared.diagnostics import exception_report

if TYPE_CHECKING:
    from pal.core.main_context import MainContext
    from pal.plugins.package_lifecycle import PluginPackageLifecycle


def _module_cache_prefixes(
    entrypoint: str,
    *,
    plugin_id: str,
    first_party: bool,
    extra_prefixes: tuple[str, ...] = (),
) -> tuple[str, ...]:
    normalized = str(entrypoint or "").strip()
    if not normalized:
        base: tuple[str, ...] = ()
    elif first_party:
        builtin_prefix = f"pal.plugins_builtin.{plugin_id}"
        if normalized == builtin_prefix or normalized.startswith(f"{builtin_prefix}."):
            base = (builtin_prefix,)
        else:
            base = (normalized,)
    else:
        root = normalized.split(".", 1)[0]
        if root and root != "pal":
            base = (root,)
        else:
            base = (normalized,)
    prefixes: list[str] = []
    for prefix in [*base, *extra_prefixes]:
        clean = str(prefix or "").strip()
        if clean and clean not in prefixes:
            prefixes.append(clean)
    return tuple(prefixes)


def _record_reload_prefixes(record: PluginRecord) -> tuple[str, ...]:
    configured = record.config.get("reload_modules") if isinstance(record.config, dict) else ()
    if not isinstance(configured, list | tuple):
        return ()
    prefixes: list[str] = []
    for item in configured:
        prefix = str(item or "").strip()
        if prefix and prefix not in prefixes:
            prefixes.append(prefix)
    return tuple(prefixes)


def _module_loaded_from(module_name: str, root: Path) -> bool:
    module = sys.modules.get(module_name)
    if module is None:
        return False
    raw_file = getattr(module, "__file__", None)
    if not raw_file:
        return False
    try:
        module_path = Path(str(raw_file)).resolve()
        return module_path == root or module_path.is_relative_to(root)
    except Exception:
        return False


@dataclass
class PluginHost:
    context: "MainContext"
    runtime_root: Path
    services: dict[str, object] = field(default_factory=dict)
    third_party_repository: PluginBundleRepository | NativePluginBundleRepository = field(default_factory=PluginBundleRepository)
    builtin_root: Path | None = None
    first_party_records: dict[str, PluginRecord] = field(default_factory=dict)
    first_party_handles: dict[str, ModuleHandle] = field(default_factory=dict)
    third_party_handles: dict[str, ModuleHandle] = field(default_factory=dict)
    generations: Mapping[str, PluginGeneration] = field(default_factory=dict)
    # An unsuccessful start can own resources before it returns a module handle.
    _pending_rollbacks: Mapping[str, Rollback] = field(default_factory=dict)
    manifests: dict[str, PluginManifest] = field(default_factory=dict)
    module_to_plugin: dict[str, str] = field(default_factory=dict)
    owner_id: str = "plugins"
    first_party_disabled: set[str] = field(default_factory=set)
    scan_errors: list[str] = field(default_factory=list)
    shutdown_errors: list[str] = field(default_factory=list)
    last_scan_status: str = PLUGIN_STATUS_DISCOVERED
    _generation_counter: int = 0
    _management_handle: ModuleHandle | None = None
    _attaching: set[str] = field(default_factory=set)
    native_data: NativePluginData | None = field(default=None, repr=False)
    _membership: NativePluginMembership | None = field(default=None, init=False, repr=False)
    _attachment: NativeAttachCoordinator | None = field(default=None, init=False, repr=False)
    _batch: NativeBatchCoordinator | None = field(default=None, init=False, repr=False)
    _management: NativeManagementCoordinator | None = field(default=None, init=False, repr=False)
    _retirement: NativeRetirementCoordinator | None = field(default=None, init=False, repr=False)
    _publication: NativePublicationCoordinator | None = field(default=None, init=False, repr=False)
    _scope_rollback: NativeScopeRollbackCoordinator | None = field(default=None, init=False, repr=False)

    def __post_init__(self) -> None:
        from pal.plugins.settings import PluginSettings
        self.settings: PluginSettings | NativePluginSettings
        if self.native_data is None:
            self.settings = PluginSettings(self.runtime_root)
        else:
            self.third_party_repository = self.native_data.repository
            self.settings = self.native_data.preferences
            if self.generations or self._pending_rollbacks:
                raise RuntimeError("native plugin membership requires an empty initial host")
            self._membership = self.native_data.membership()
            self._attachment = self.native_data.attach_coordinator()
            self._batch = self.native_data.batch_coordinator()
            self._management = self.native_data.management_coordinator()
            self._retirement = self.native_data.retirement_coordinator()
            self._scope_rollback = self.native_data.scope_rollback()
            self._publication = self.native_data.publication_coordinator()
            self.generations = self._membership.generations
            self._pending_rollbacks = self._membership.rollbacks
        if self.builtin_root is None:
            self.builtin_root = self.runtime_root / "plugins" / "_builtin"
        self.context.lifecycle_owner_registry.register_owner(self)

    def third_party_root(self) -> Path:
        return self.runtime_root / "plugins" / "community"

    @property
    def package_lifecycle(self) -> PluginPackageLifecycle:
        from pal.plugins.package_lifecycle import PluginPackageLifecycle
        return PluginPackageLifecycle(self)

    def bootstrap(self) -> None:
        self.rescan()
        if self._batch is not None:
            self._run_lifecycle_batch(BatchMode.STARTUP)
            return
        try:
            order = self._topological_order()
        except ValueError:
            order = sorted(self.manifests)
        for plugin_id in order:
            record = self._record(plugin_id)
            if record is not None and record.enabled:
                self._attach_with_dependencies(plugin_id)

    def publish_management_capabilities(self) -> ModuleHandle:
        if self._management_handle is not None:
            return self._management_handle
        from pal.plugins.capabilities import build_management_handle

        handle = build_management_handle(self)
        self.context.publish_module_capabilities(handle)
        self.context.port_registry["core:plugins"] = self
        self._management_handle = handle
        return handle

    async def shutdown_async(self) -> None:
        # Channel transports and provider hooks may belong to the calling loop.
        # Keep that loop running while the synchronous lifecycle owner drains.
        task = asyncio.create_task(asyncio.to_thread(self.shutdown))
        try:
            await asyncio.shield(task)
        except asyncio.CancelledError:
            while not task.done():
                try:
                    await asyncio.shield(task)
                except asyncio.CancelledError:
                    continue
            task.result()
            raise

    def shutdown(self) -> None:
        self.shutdown_errors = []
        try:
            self._shutdown_owned()
        except (Exception, asyncio.CancelledError) as exc:
            self.shutdown_errors.append(exception_report(exc))

    def _shutdown_owned(self) -> None:
        if self._publication is not None and self._publication.active():
            raise RuntimeError("plugin publication retains an unconfirmed transaction")
        if self._scope_rollback is not None and self._scope_rollback.active():
            raise RuntimeError("plugin scope rollback retains an unconfirmed transaction")
        if self._retirement is not None and self._retirement.active():
            raise RuntimeError("plugin retirement retains an unconfirmed transaction")
        if self._management is not None and self._management.active():
            raise RuntimeError("plugin management retains an unconfirmed transaction")
        if self.native_data is not None and self.native_data.closed:
            if (self.generations or self._pending_rollbacks or self._management_handle is not None
                    or self.context.port_registry.get("core:plugins") is self):
                raise RuntimeError("plugin data closed with retained lifecycle owners")
            return
        if self._management_handle is not None:
            self.context.withdraw_module_capabilities(self._management_handle)
            if self._management_handle.shutdown_sync:
                self._management_handle.shutdown_sync()
                self._management_handle.shutdown_sync = None
        if self._batch is not None:
            result = self._run_lifecycle_batch(BatchMode.SHUTDOWN)
            if result.status != RuntimeStatus.OK:
                if result.blocked_by:
                    raise RuntimeError(f"plugin '{result.blocked_by}' cleanup remains owned; dependencies retained"
                                       + (f": {result.diagnostic}" if result.diagnostic else ""))
                raise RuntimeError("plugin shutdown retained lifecycle owners")
        else:
            for plugin_id in reversed(self._topological_order(attached_only=True)):
                if self._detach_generation(plugin_id) != RuntimeStatus.OK:
                    record = self._record(plugin_id)
                    diagnostic = record.last_error if record is not None else ""
                    raise RuntimeError(f"plugin '{plugin_id}' cleanup remains owned; dependencies retained"
                                       + (f": {diagnostic}" if diagnostic else ""))
            if self.generations or self._pending_rollbacks:
                raise RuntimeError("plugin shutdown retained lifecycle owners")
        if self._management_handle is not None:
            self._management_handle = None
        if self.context.port_registry.get("core:plugins") is self:
            self.context.port_registry.pop("core:plugins", None)

    def rescan(self) -> dict[str, Any]:
        self.scan_errors = []
        first_party = self._scan_first_party_manifests()
        third_party = self._scan_third_party_manifests()
        from pal.channel.plugin import scan_channel_plugins
        scan_channel_plugins(self)
        try:
            self._topological_order()
        except ValueError as exc:
            self.scan_errors.append(exception_report(exc))
        self.last_scan_status = RuntimeStatus.OK if not self.scan_errors else RuntimeStatus.ERROR
        return {
            "first_party_discovered": len(first_party),
            "third_party_discovered": len(third_party),
            "scan_errors": list(self.scan_errors),
        }

    def rescan_and_attach_new_first_party(self) -> dict[str, Any]:
        existing_first_party_ids = set(self.first_party_records)
        attached_before = {
            plugin_id
            for plugin_id, record in self.first_party_records.items()
            if record.attached
        }
        result = self.rescan()
        newly_discovered = [
            plugin_id
            for plugin_id in self.first_party_records
            if plugin_id not in existing_first_party_ids
        ]
        attached_now: list[str] = []
        attach_errors: dict[str, str] = {}
        for plugin_id in newly_discovered:
            record = self.first_party_records.get(plugin_id)
            if record is None or not record.enabled or plugin_id in attached_before:
                continue
            status = self._attach_with_dependencies(plugin_id)
            if status == RuntimeStatus.OK:
                attached_now.append(plugin_id)
                continue
            attach_errors[plugin_id] = str(record.last_error or status)
        result.update(
            {
                "new_first_party_plugins": newly_discovered,
                "attached_new_first_party_plugins": attached_now,
                "attach_errors": attach_errors,
            }
        )
        return result

    def show_summary(self) -> dict[str, Any]:
        records = self.list_plugin_summaries()
        return {
            "first_party_count": len([item for item in records if item["source"] == PLUGIN_SOURCE_FIRST_PARTY]),
            "third_party_count": len([item for item in records if item["source"] == PLUGIN_SOURCE_THIRD_PARTY]),
            "attached_count": len([item for item in records if item["attached"]]),
            "enabled_count": len([item for item in records if item["enabled"]]),
            "scan_status": self.last_scan_status,
            "scan_errors": list(self.scan_errors),
            "builtin_root": str(self.builtin_root),
            "third_party_root": str(self.third_party_root()),
            "generation_count": len(self.generations),
            "cleanup_pending_count": sum(item["cleanup_pending"] for item in records),
        }

    def list_plugin_summaries(self) -> list[dict[str, Any]]:
        records = list(self.first_party_records.values())
        records.extend(record for row in self.third_party_repository.list_all()
                       if (record := self._record(row.plugin_id)) is not None)
        items = []
        for record in records:
            generation = self.generations.get(record.plugin_id)
            items.append({
                "plugin_id": record.plugin_id, "name": record.plugin_id,
                "module_id": record.module_id, "source": record.source,
                "version": record.version, "enabled": record.enabled, "attached": record.attached,
                "lifecycle_state": record.last_load_status,
                "generation": generation.number if generation is not None else 0,
                "cleanup_pending": bool(generation and (generation.cleanup_started or generation.cleanup_errors))
                                   or record.plugin_id in self._pending_rollbacks,
            })
        return sorted(items, key=lambda item: (item["source"], item["plugin_id"]))

    def inspect_plugin(self, plugin_id: str) -> dict[str, Any] | None:
        record = self._record(plugin_id)
        if record is None:
            return None
        from pal.shared.inspection import inspection_snapshot
        from pal.packages.service import PackageService
        generation = self.generations.get(plugin_id)
        manifest = self.manifests.get(plugin_id)
        payload = {key: value for key, value in record.__dict__.items() if key != "config"}
        payload.update({
            "name": plugin_id, "config_keys": sorted(record.config),
            "generation": generation.number if generation is not None else 0,
            "lifecycle_protocol": manifest.lifecycle_protocol if manifest else record.lifecycle_protocol,
            "requires_plugins": list(manifest.requires_plugins if manifest else record.requires_plugins),
            "requires_ports": list(manifest.requires_ports if manifest else record.requires_ports),
            "blocked_by": list(self._blocked_by(plugin_id)),
            "suspended_by": list(record.config.get("suspended_by", [])),
            "lifecycle_state": record.last_load_status,
            "logical_unload_committed": bool(generation and generation.cleanup_started),
            "cleanup_pending": bool(generation and (generation.cleanup_started or generation.cleanup_errors))
                               or plugin_id in self._pending_rollbacks,
            "cleanup_errors": list(generation.cleanup_errors) if generation is not None else [],
        })
        legacy_channel = manifest.legacy_channel if manifest is not None else record.config.get("legacy_channel", False)
        kind = "provider" if legacy_channel else ("builtin" if record.source == PLUGIN_SOURCE_FIRST_PARTY else "plugin")
        return inspection_snapshot(payload, sections={
            "installation": lambda: PackageService(self.runtime_root).status(name=plugin_id, kind=kind),
        })

    def list_plugins(self) -> list[dict[str, Any]]:
        items = [record.__dict__.copy() for record in self.first_party_records.values()]
        for row in self.third_party_repository.list_all():
            items.append(
                PluginRecord(
                    plugin_id=row.plugin_id,
                    source=PLUGIN_SOURCE_THIRD_PARTY,
                    entrypoint=row.entrypoint,
                    version=row.version,
                    filesystem_path=row.filesystem_path,
                    enabled=row.enabled,
                    attached=row.attached,
                    last_load_status=row.last_load_status,
                    last_error=row.last_error,
                    module_id=None,
                    config=dict(row.config_blob or {}),
                ).__dict__
            )
        for item in items:
            manifest = self.manifests.get(str(item["plugin_id"]))
            generation = self.generations.get(str(item["plugin_id"]))
            item.update(
                {
                    "generation": generation.number if generation is not None else 0,
                    "lifecycle_protocol": manifest.lifecycle_protocol if manifest else "",
                    "requires_plugins": list(manifest.requires_plugins) if manifest else [],
                    "requires_ports": list(manifest.requires_ports) if manifest else [],
                    "blocked_by": list(self._blocked_by(str(item["plugin_id"]))),
                    "suspended_by": list(item.get("config", {}).get("suspended_by", [])),
                    "lifecycle_state": item.get("last_load_status"),
                    "logical_unload_committed": bool(generation and generation.cleanup_started),
                    "cleanup_pending": bool(generation and (generation.cleanup_started or generation.cleanup_errors))
                    or str(item["plugin_id"]) in self._pending_rollbacks,
                }
            )
            from pal.packages.service import PackageService
            kind = "builtin" if item["source"] == PLUGIN_SOURCE_FIRST_PARTY else "plugin"
            records = PackageService(self.runtime_root).status(name=str(item["plugin_id"]), kind=kind)["items"]
            if records:
                item["installation"] = {key: records[0].get(key) for key in ("status", "stage", "version", "environment", "error")}
        return sorted(items, key=lambda item: (item["source"], item["plugin_id"]))

    def forget_uninstalled(self, plugin_id: str) -> None:
        if plugin_id in self.generations or plugin_id in self._pending_rollbacks:
            raise RuntimeError("Cannot forget a plugin with a remaining generation")
        manager = self.context.port_registry.get("channel:provider_manager")
        if manager is not None and plugin_id in manager.plugin_provider_ids:
            manager._remove_discovered_provider(plugin_id, reason="plugin_uninstalled")
            manager.plugin_provider_ids.discard(plugin_id)
        self.manifests.pop(plugin_id, None)
        self.third_party_handles.pop(plugin_id, None)
        self.module_to_plugin = {key: owner for key, owner in self.module_to_plugin.items() if owner != plugin_id}
        self.third_party_repository.delete(plugin_id)

    def attach(self, plugin_id: str) -> dict[str, Any]:
        """Load an enabled plugin, preserving an already attached generation."""
        return self._activate(plugin_id, reload=False)

    def _operation_result(self, plugin_id: str, status: str, **facts: Any) -> dict[str, Any]:
        result = {"status": status, "plugin_id": plugin_id, **facts}
        record = self._record(plugin_id)
        if record is not None:
            result.update(attached=bool(record.attached), enabled=bool(record.enabled))
        if status != RuntimeStatus.OK:
            failed = self._record(str(facts.get("blocked_by") or plugin_id))
            result["error"] = str((failed.last_error if failed else "") or facts.get("reason") or f"Plugin operation returned {status} for {plugin_id}")
            load_status = failed.last_load_status if failed else "not_found"
            result["error_code"] = "plugin_" + (load_status if load_status in {"load_failed", "cleanup_failed", "not_found"} else "operation_failed")
            failed_id = str(facts.get("blocked_by") or plugin_id)
            generation = self.generations.get(failed_id)
            if failed_id in self._pending_rollbacks:
                result.update(
                    cleanup_pending=True, cleanup_plugin_id=failed_id, retry="reconcile_first",
                    recovery_hint=(f"Plugin {failed_id!r} failed to attach and still owns cleanup work. "
                                   "Retry manage_plugin operation=detach for that plugin before attaching or replacing it."),
                )
            if generation is not None and generation.cleanup_started:
                result.update(
                    logical_unload_committed=True, cleanup_pending=True,
                    cleanup_plugin_id=failed_id, retry="reconcile_first",
                    recovery_hint=(f"Plugin {failed_id!r} is logically detached and its entry remains closed. "
                                   "Resource cleanup is incomplete; inspect the error and retry manage_plugin operation=detach "
                                   "for that plugin before attaching or replacing it."),
                )
                result["error"] = f"Resource cleanup incomplete for logically detached plugin {failed_id!r}.\n" + result["error"]
        return result

    def reattach(self, plugin_id: str) -> dict[str, Any]:
        """Replace the generation and restore dependents suspended by the reload."""
        return self._activate(plugin_id, reload=True)

    def _activate(self, plugin_id: str, *, reload: bool) -> dict[str, Any]:
        if self._management is not None:
            return self._run_management(ManagementMode.RELOAD if reload else ManagementMode.ATTACH, plugin_id)
        from pal.packages.uninstall import removal_record
        if removal_record(self.runtime_root, plugin_id):
            return {"status": RuntimeStatus.ERROR, "plugin_id": plugin_id, "reason": "plugin_uninstalled_or_removal_pending"}
        record = self._record(plugin_id)
        if record is None:
            return {"status": RuntimeStatus.NOT_FOUND, "plugin_id": plugin_id}
        if not record.enabled:
            return _plugin_disabled_result(plugin_id)
        if plugin_id in self._pending_rollbacks:
            if not reload:
                return self._operation_result(plugin_id, RuntimeStatus.ERROR, reason="plugin_cleanup_pending")
            detached = self.detach(plugin_id)
            if detached["status"] != RuntimeStatus.OK:
                return detached
        if not reload and plugin_id in self.generations:
            return {
                "status": RuntimeStatus.OK if record.attached else RuntimeStatus.ERROR,
                "plugin_id": plugin_id,
                "enabled": record.enabled,
                "attached": record.attached,
                **({"reason": "plugin_cleanup_pending", "error": record.last_error} if not record.attached else {}),
            }
        if reload and plugin_id in self.generations:
            detached = self.detach(plugin_id)
            if detached["status"] != RuntimeStatus.OK:
                return detached
        status = self._attach_with_dependencies(plugin_id)
        return self._operation_result(plugin_id, status)

    def detach(self, plugin_id: str) -> dict[str, Any]:
        if self._batch is not None:
            step = self._run_lifecycle_batch(BatchMode.DETACH, plugin_id)
            if step.status is RuntimeStatus.NOT_FOUND and not step.ticket:
                return {"status": RuntimeStatus.NOT_FOUND, "plugin_id": plugin_id}
            return self._operation_result(plugin_id, step.status, **({"blocked_by": step.blocked_by} if step.blocked_by else {}))
        if self._record(plugin_id) is None:
            return {"status": RuntimeStatus.NOT_FOUND, "plugin_id": plugin_id}
        affected = self._dependents_of(plugin_id, transitive=True, attached_only=True)
        for dependent in reversed(self._topological_subset(affected)):
            self._mark_suspended(dependent, plugin_id)
            status = self._detach_generation(dependent)
            if status != RuntimeStatus.OK:
                return self._operation_result(plugin_id, status, blocked_by=dependent)
        status = self._detach_generation(plugin_id)
        return self._operation_result(plugin_id, status)

    def _run_lifecycle_batch(self, mode: BatchMode, plugin_id: str = "") -> BatchStep:
        coordinator = self._batch
        assert coordinator is not None
        exists = mode is not BatchMode.DETACH or self._record(plugin_id) is not None
        with coordinator.attempt(mode, plugin_id, exists, self._dependency_declarations()) as step:
            while step.action is not BatchAction.DONE:
                action, target = step.action, step.target
                payload: BatchPayload
                if action is BatchAction.PROBE_ENABLED:
                    record = self._record(target)
                    payload = bool(record and record.enabled)
                elif action is BatchAction.ATTACH:
                    payload = batch_receipt(self._attach_with_dependencies(target))
                elif action is BatchAction.SUSPEND:
                    self._mark_suspended(target, plugin_id)
                    payload = None
                elif action is BatchAction.DETACH:
                    status = self._detach_generation(target)
                    record = self._record(target) if status != RuntimeStatus.OK and mode is BatchMode.SHUTDOWN else None
                    payload = batch_receipt(status, str(record.last_error or "") if record is not None else "")
                elif action is BatchAction.VERIFY_EMPTY:
                    payload = not self.generations and not self._pending_rollbacks
                else:
                    raise RuntimeError("unknown native plugin lifecycle batch effect")
                step = coordinator.settle(step, payload)
            return step

    # --- module lifecycle owner ---

    def owns_module(self, module_id: str) -> bool:
        return str(module_id or "").strip() in self.module_to_plugin

    def detach_module(self, module_id: str) -> ModuleLifecycleOwnerResult:
        plugin_id = self.module_to_plugin.get(str(module_id or "").strip())
        if not plugin_id:
            return lifecycle_owner_not_found(module_id, self.owner_id)
        result = self.detach(plugin_id)
        return self._owner_result(module_id, plugin_id, result, fresh_instance=False)

    def attach_module(self, module_id: str) -> ModuleLifecycleOwnerResult:
        plugin_id = self.module_to_plugin.get(str(module_id or "").strip())
        if not plugin_id:
            return lifecycle_owner_not_found(module_id, self.owner_id)
        was_attached = plugin_id in self.generations
        result = self.attach(plugin_id)
        return self._owner_result(module_id, plugin_id, result, fresh_instance=not was_attached)

    def reload_module(self, module_id: str) -> ModuleLifecycleOwnerResult:
        plugin_id = self.module_to_plugin.get(str(module_id or "").strip())
        if not plugin_id:
            return lifecycle_owner_not_found(module_id, self.owner_id)
        result = self.reattach(plugin_id)
        return self._owner_result(module_id, plugin_id, result, fresh_instance=True)

    def enable(self, plugin_id: str) -> dict[str, Any]:
        if self._management is not None:
            return self._run_management(ManagementMode.ENABLE, plugin_id)
        from pal.packages.uninstall import removal_record
        if removal_record(self.runtime_root, plugin_id):
            return {"status": RuntimeStatus.ERROR, "plugin_id": plugin_id, "reason": "plugin_uninstalled_or_removal_pending"}
        if plugin_id in self.first_party_records:
            record = self.first_party_records[plugin_id]
            was_disabled = plugin_id in self.first_party_disabled
            previous_enabled = bool(record.enabled)
            self.first_party_disabled.discard(plugin_id)
            record.enabled = True
            if record.attached:
                self.settings.set("plugin.enabled:" + plugin_id, True)
                return {"status": RuntimeStatus.OK, "plugin_id": plugin_id, "enabled": True}
            status = RuntimeStatus.ERROR
            try:
                status = self._attach_with_dependencies(plugin_id)
            finally:
                if status != RuntimeStatus.OK:
                    record.enabled = previous_enabled
                    if was_disabled:
                        self.first_party_disabled.add(plugin_id)
            if status == RuntimeStatus.OK:
                self.settings.set("plugin.enabled:" + plugin_id, True)
            return self._operation_result(plugin_id, status)
        original = self.third_party_repository.get(plugin_id)
        if original is None:
            return {"status": RuntimeStatus.NOT_FOUND, "plugin_id": plugin_id}
        previous_enabled = bool(original.enabled)
        row = self.third_party_repository.set_enabled(plugin_id, True)
        if row is None:
            return {"status": RuntimeStatus.NOT_FOUND, "plugin_id": plugin_id}
        status = RuntimeStatus.ERROR
        try:
            status = self._attach_with_dependencies(plugin_id)
        finally:
            if status != RuntimeStatus.OK:
                self.third_party_repository.set_enabled(plugin_id, previous_enabled)
        return self._operation_result(plugin_id, status)

    def disable(self, plugin_id: str) -> dict[str, Any]:
        if self._management is not None:
            return self._run_management(ManagementMode.DISABLE, plugin_id)
        if plugin_id in self.first_party_records:
            record = self.first_party_records[plugin_id]
            if plugin_id in self.generations or plugin_id in self._pending_rollbacks:
                result = self.detach(plugin_id)
                if result["status"] != RuntimeStatus.OK:
                    return result
            self.settings.set("plugin.enabled:" + plugin_id, False)
            self.first_party_disabled.add(plugin_id)
            record.enabled = False
            record.last_load_status = PLUGIN_STATUS_DISABLED
            return {"status": RuntimeStatus.OK, "plugin_id": plugin_id, "enabled": False}
        row = self.third_party_repository.get(plugin_id)
        if row is None:
            return {"status": RuntimeStatus.NOT_FOUND, "plugin_id": plugin_id}
        if plugin_id in self.generations or plugin_id in self._pending_rollbacks:
            result = self.detach(plugin_id)
            if result["status"] != RuntimeStatus.OK:
                return result
        row = self.third_party_repository.set_enabled(plugin_id, False)
        if row is None:
            return {"status": RuntimeStatus.NOT_FOUND, "plugin_id": plugin_id}
        self.third_party_repository.set_attached(plugin_id, False)
        return {"status": RuntimeStatus.OK, "plugin_id": plugin_id, "enabled": False}

    def _run_management(self, mode: ManagementMode, plugin_id: str) -> dict[str, Any]:
        coordinator = self._management
        assert coordinator is not None
        from pal.packages.uninstall import removal_record
        removal = mode is not ManagementMode.DISABLE and bool(removal_record(self.runtime_root, plugin_id))
        record = None if removal else self._record(plugin_id)
        source = (ManagementSource.MISSING if record is None else
                  ManagementSource.FIRST_PARTY if record.source == PLUGIN_SOURCE_FIRST_PARTY else ManagementSource.THIRD_PARTY)
        facts = (int(source), removal, bool(record and record.enabled), bool(record and record.attached),
                 plugin_id in self.generations, plugin_id in self._pending_rollbacks, plugin_id in self.first_party_disabled)
        detached: dict[str, Any] | None = None
        primary: BaseException | None = None
        with coordinator.attempt(mode, plugin_id, facts) as step:
            while step.action is not ManagementAction.DONE:
                try:
                    action, target = step.action, step.target
                    if target != plugin_id or step.source != source:
                        raise RuntimeError("native plugin management identity mismatch")
                    payload: ManagementPayload
                    if action is ManagementAction.DETACH:
                        detached = self.detach(target)
                        payload = batch_receipt(detached["status"])
                    elif action is ManagementAction.PROBE_GENERATION:
                        payload = target in self.generations
                    elif action is ManagementAction.STAGE_ENABLE:
                        if step.source is ManagementSource.FIRST_PARTY:
                            assert record is not None
                            self.first_party_disabled.discard(target)
                            record.enabled = True
                            payload = True
                        else:
                            payload = self.third_party_repository.set_enabled(target, True) is not None
                    elif action is ManagementAction.ATTACH:
                        try:
                            status = self._attach_with_dependencies(target)
                        except BaseException as failure:
                            if mode is not ManagementMode.ENABLE:
                                raise
                            # Native decides whether/how to restore the
                            # staged preference. Preserve the original failure.
                            primary = failure
                            status = RuntimeStatus.ERROR
                        payload = batch_receipt(status)
                    elif action is ManagementAction.RESTORE_ENABLE:
                        if step.source is ManagementSource.FIRST_PARTY:
                            assert record is not None
                            record.enabled = step.previous_enabled
                            if step.previously_disabled:
                                self.first_party_disabled.add(target)
                            payload = True
                        else:
                            payload = self.third_party_repository.set_enabled(target, step.previous_enabled) is not None
                    elif action is ManagementAction.COMMIT_ENABLE:
                        self.settings.set("plugin.enabled:" + target, True)
                        payload = True
                    elif action is ManagementAction.DISABLE_WRITE:
                        if step.source is ManagementSource.FIRST_PARTY:
                            assert record is not None
                            self.settings.set("plugin.enabled:" + target, False)
                            self.first_party_disabled.add(target)
                            record.enabled = False
                            record.last_load_status = PLUGIN_STATUS_DISABLED
                            payload = True
                        else:
                            payload = self.third_party_repository.set_enabled(target, False) is not None
                            if payload:
                                self.third_party_repository.set_attached(target, False)
                    else:
                        raise RuntimeError("unknown native plugin management effect")
                    step = coordinator.settle(step, payload)
                except BaseException as failure:
                    if primary is not None:
                        primary.add_note(f"native plugin enable settlement failed: {failure}")
                        raise primary
                    raise
            if primary is not None:
                if step.result is ManagementResult.RESTORE_FAILED:
                    primary.add_note(step.diagnostic)
                raise primary
            result = step.result
            if result is ManagementResult.REMOVAL_PENDING:
                return {"status": step.status, "plugin_id": plugin_id, "reason": "plugin_uninstalled_or_removal_pending"}
            if result is ManagementResult.MISSING:
                return {"status": step.status, "plugin_id": plugin_id}
            if result is ManagementResult.DISABLED:
                return _plugin_disabled_result(plugin_id)
            if result is ManagementResult.CLEANUP_PENDING:
                return self._operation_result(plugin_id, step.status, reason="plugin_cleanup_pending")
            if result is ManagementResult.PRESERVED:
                assert record is not None
                return {"status": step.status, "plugin_id": plugin_id,
                        "enabled": record.enabled, "attached": record.attached,
                        **({"reason": "plugin_cleanup_pending", "error": record.last_error} if step.status != RuntimeStatus.OK else {})}
            if result is ManagementResult.DETACH_REFUSED:
                assert detached is not None
                return detached
            if result is ManagementResult.ENABLED or result is ManagementResult.DISABLED_WRITTEN:
                return {"status": step.status, "plugin_id": plugin_id, "enabled": result is ManagementResult.ENABLED}
            if result is ManagementResult.OPERATION:
                return self._operation_result(plugin_id, step.status)
            if result is ManagementResult.RESTORE_FAILED:
                raise RuntimeError(step.diagnostic)
            raise RuntimeError("unknown native plugin management terminal receipt")

    # --- scanning ---

    def _scan_first_party_manifests(self) -> list[PluginManifest]:
        manifests: list[PluginManifest] = []
        if not self.builtin_root.exists():
            return manifests
        for manifest_path in sorted(self.builtin_root.glob("*/plugin.toml")):
            try:
                manifest = self._read_manifest(manifest_path)
            except Exception as exc:
                self.scan_errors.append(f"{manifest_path}:\n{exception_report(exc)}")
                continue
            self.manifests[manifest.plugin_id] = manifest
            record = self.first_party_records.get(manifest.plugin_id)
            if record is None:
                self.first_party_records[manifest.plugin_id] = PluginRecord(
                    plugin_id=manifest.plugin_id,
                    source=PLUGIN_SOURCE_FIRST_PARTY,
                    entrypoint=manifest.entrypoint,
                    version=manifest.version,
                    filesystem_path=manifest.filesystem_path,
                    enabled=(manifest.enabled_by_default if self.settings.get("plugin.enabled:" + manifest.plugin_id) is None
                             else self.settings.get("plugin.enabled:" + manifest.plugin_id)),
                    attached=False,
                    last_load_status=PLUGIN_STATUS_DISCOVERED,
                    config={
                        "reload_modules": list(manifest.reload_modules),
                        "suspended_by": [],
                    },
                    lifecycle_protocol=manifest.lifecycle_protocol,
                    requires_plugins=manifest.requires_plugins,
                    requires_ports=manifest.requires_ports,
                )
            else:
                record.entrypoint = manifest.entrypoint
                record.version = manifest.version
                record.filesystem_path = manifest.filesystem_path
                record.config["reload_modules"] = list(manifest.reload_modules)
                record.lifecycle_protocol = manifest.lifecycle_protocol
                record.requires_plugins = manifest.requires_plugins
                record.requires_ports = manifest.requires_ports
            manifests.append(manifest)
        return manifests

    def _scan_third_party_manifests(self) -> list[PluginManifest]:
        manifests: list[PluginManifest] = []
        root = self.third_party_root()
        root.mkdir(parents=True, exist_ok=True)
        for manifest_path in sorted(root.glob("*/plugin.toml")):
            try:
                from pal.packages.uninstall import removal_record
                manifest = self._read_manifest(manifest_path)
                removal = removal_record(self.runtime_root, manifest.plugin_id)
                if removal:
                    # Failed cleanup still needs its dependency graph on retry.
                    if manifest.plugin_id not in self.generations and manifest.plugin_id not in self._pending_rollbacks:
                        self.manifests.pop(manifest.plugin_id, None)
                    continue
            except Exception as exc:
                self.scan_errors.append(f"{manifest_path}:\n{exception_report(exc)}")
                try:
                    raw = tomllib.loads(manifest_path.read_text(encoding="utf-8"))
                    plugin_id = str(raw.get("plugin_id") or manifest_path.parent.name)
                    self.third_party_repository.upsert_discovered(
                        plugin_id=plugin_id,
                        entrypoint=str(raw.get("entrypoint") or ""),
                        version=str(raw.get("version") or ""),
                        filesystem_path=str(manifest_path.parent),
                        enabled_by_default=False,
                    )
                    self.third_party_repository.set_load_status(
                        plugin_id,
                        status=PLUGIN_STATUS_UNSUPPORTED,
                        error_text=exception_report(exc),
                    )
                except Exception as record_exc:
                    self.scan_errors.append("Recording the invalid manifest also failed:\n" + exception_report(record_exc))
                continue
            if manifest.plugin_id in self.first_party_records:
                self.third_party_repository.upsert_discovered(
                    plugin_id=manifest.plugin_id,
                    entrypoint=manifest.entrypoint,
                    version=manifest.version,
                    filesystem_path=manifest.filesystem_path,
                    enabled_by_default=False,
                )
                self.third_party_repository.set_load_status(
                    manifest.plugin_id,
                    status=PLUGIN_STATUS_LOAD_FAILED,
                    error_text="plugin_id conflicts with first-party plugin",
                )
            else:
                self.manifests[manifest.plugin_id] = manifest
                new_record = self.third_party_repository.get(manifest.plugin_id) is None
                self.third_party_repository.upsert_discovered(
                    plugin_id=manifest.plugin_id,
                    entrypoint=manifest.entrypoint,
                    version=manifest.version,
                    filesystem_path=manifest.filesystem_path,
                    enabled_by_default=manifest.enabled_by_default,
                )
                retained = self.settings.get("plugin.retained:" + manifest.plugin_id) if new_record else None
                if retained:
                    self.third_party_repository.set_enabled(manifest.plugin_id, retained["enabled"])
                    restored = {key: value for key, value in retained["config"].items() if key != "suspended_by"}
                    self.third_party_repository.set_config(manifest.plugin_id, restored)
                row = self.third_party_repository.get(manifest.plugin_id)
                prior = dict(row.config_blob or {}) if row is not None else {}
                self.third_party_repository.set_config(
                    manifest.plugin_id,
                    {
                        **prior,
                        "reload_modules": list(manifest.reload_modules),
                        "lifecycle_protocol": manifest.lifecycle_protocol,
                        "module_id": manifest.module_id,
                        "requires_plugins": list(manifest.requires_plugins),
                        "requires_ports": list(manifest.requires_ports),
                    },
                )
            manifests.append(manifest)
        return manifests

    def _read_manifest(self, manifest_path: Path) -> PluginManifest:
        payload = tomllib.loads(manifest_path.read_text(encoding="utf-8"))
        subscribed = payload.get("subscribed_events", [])
        uninstall = payload.get("uninstall", {})
        if not isinstance(uninstall, dict):
            raise ValueError("uninstall must be a table")
        data_paths = uninstall.get("data_paths")
        if data_paths is not None and (not isinstance(data_paths, list) or any(not isinstance(p, str) for p in data_paths)):
            raise ValueError("uninstall.data_paths must be an array of strings")
        protocol = str(payload.get("lifecycle_protocol") or "").strip()
        if protocol != PLUGIN_LIFECYCLE_RAII_V1:
            raise ValueError(f"unsupported lifecycle_protocol: {protocol or '<missing>'}")
        module_id = str(payload.get("module_id") or payload.get("plugin_id") or "").strip()
        if not module_id:
            raise ValueError("module_id is required")
        channel = payload.get("channel", {})
        if not isinstance(channel, dict):
            raise ValueError("channel must be a table")
        endpoint_types = channel.get("endpoint_types", [])
        if (not isinstance(endpoint_types, list)
                or any(not isinstance(t, str) or not t.strip() for t in endpoint_types)
                or len(set(endpoint_types)) != len(endpoint_types)):
            raise ValueError("channel.endpoint_types must be unique nonempty strings")
        if endpoint_types:
            existing = self.context.module_registry.get(module_id)
            if existing is not None and self.module_to_plugin.get(module_id) != str(payload["plugin_id"]):
                raise ValueError("channel plugin module_id is already owned")
        return PluginManifest(
            channel_endpoint_types=tuple(endpoint_types),
            plugin_id=str(payload["plugin_id"]),
            entrypoint=str(payload["entrypoint"]),
            version=str(payload["version"]),
            enabled_by_default=bool(payload.get("enabled_by_default", True)),
            filesystem_path=str(manifest_path.parent),
            subscribed_events=tuple(str(e) for e in subscribed) if isinstance(subscribed, list) else (),
            reload_modules=tuple(str(e) for e in payload.get("reload_modules", []) if str(e).strip())
            if isinstance(payload.get("reload_modules"), list)
            else (),
            lifecycle_protocol=protocol,
            module_id=module_id,
            requires_plugins=tuple(str(e).strip() for e in payload.get("requires_plugins", []) if str(e).strip()),
            requires_ports=tuple(str(e).strip() for e in payload.get("requires_ports", []) if str(e).strip()),
            data_paths=tuple(data_paths) if data_paths is not None else None,
        )

    # --- RAII v1 lifecycle ---

    def _record(self, plugin_id: str) -> PluginRecord | None:
        record = self.first_party_records.get(plugin_id)
        if record is not None:
            return record
        row = self.third_party_repository.get(plugin_id)
        if row is None:
            return None
        config = dict(row.config_blob or {})
        manifest = self.manifests.get(plugin_id)
        return PluginRecord(
            plugin_id=plugin_id,
            source=PLUGIN_SOURCE_THIRD_PARTY,
            entrypoint=row.entrypoint,
            version=row.version,
            filesystem_path=row.filesystem_path,
            enabled=bool(row.enabled),
            attached=bool(row.attached),
            last_load_status=row.last_load_status,
            last_error=row.last_error,
            module_id=(manifest.module_id if manifest else str(config.get("module_id") or "")) or None,
            config=config,
            lifecycle_protocol=manifest.lifecycle_protocol if manifest else str(config.get("lifecycle_protocol") or ""),
            requires_plugins=manifest.requires_plugins if manifest else tuple(config.get("requires_plugins") or ()),
            requires_ports=manifest.requires_ports if manifest else tuple(config.get("requires_ports") or ()),
        )

    def _set_state(self, plugin_id: str, *, attached: bool, status: str, error: str | None = None) -> None:
        record = self.first_party_records.get(plugin_id)
        if record is not None:
            record.attached = attached
            record.last_load_status = status
            record.last_error = error
            generation = self.generations.get(plugin_id)
            record.generation = generation.number if generation is not None else record.generation
            return
        self.third_party_repository.set_attached(plugin_id, attached)
        self.third_party_repository.set_load_status(plugin_id, status=status, error_text=error)

    def _dependency_declarations(self) -> tuple[GraphNode, ...]:
        # Manifest payloads and generation handles remain extension-owned.
        # Native receives only the exact declaration and membership facts.
        return tuple((plugin_id, tuple(manifest.requires_plugins), tuple(manifest.requires_ports),
                      plugin_id in self.generations or plugin_id in self._pending_rollbacks)
                     for plugin_id, manifest in self.manifests.items())

    def _blocked_by(self, plugin_id: str) -> tuple[str, ...]:
        if self.native_data is not None:
            return self.native_data.graph((2, plugin_id, False, False,
                                           self._dependency_declarations(), tuple(self.context.port_registry)))
        manifest = self.manifests.get(plugin_id)
        if manifest is None:
            return ("manifest",)
        blocked = [dep for dep in manifest.requires_plugins if dep not in self.manifests]
        blocked.extend(port for port in manifest.requires_ports if port not in self.context.port_registry)
        return tuple(dict.fromkeys(blocked))

    def _topological_order(self, *, attached_only: bool = False) -> list[str]:
        if self.native_data is not None:
            return list(self.native_data.graph((0, "", False, attached_only,
                                                self._dependency_declarations(), ())))
        nodes = {
            plugin_id
            for plugin_id in self.manifests
            if not attached_only or plugin_id in self.generations or plugin_id in self._pending_rollbacks
        }
        visiting: set[str] = set()
        visited: set[str] = set()
        order: list[str] = []

        def visit(plugin_id: str) -> None:
            if plugin_id in visited:
                return
            if plugin_id in visiting:
                raise ValueError(f"plugin dependency cycle at {plugin_id}")
            visiting.add(plugin_id)
            manifest = self.manifests[plugin_id]
            for dependency in manifest.requires_plugins:
                if dependency not in self.manifests:
                    continue  # Missing dependencies block that plugin, not unrelated lifecycle work.
                if dependency in nodes:
                    visit(dependency)
            visiting.remove(plugin_id)
            visited.add(plugin_id)
            if plugin_id in nodes:
                order.append(plugin_id)

        for item in sorted(nodes):
            visit(item)
        return order

    def _topological_subset(self, plugin_ids: set[str]) -> list[str]:
        return [plugin_id for plugin_id in self._topological_order() if plugin_id in plugin_ids]

    def _dependents_of(self, plugin_id: str, *, transitive: bool, attached_only: bool) -> set[str]:
        if self.native_data is not None:
            return set(self.native_data.graph((1, plugin_id, transitive, attached_only,
                                               self._dependency_declarations(), ())))
        result: set[str] = set()
        frontier = {plugin_id}
        while frontier:
            next_frontier: set[str] = set()
            for candidate, manifest in self.manifests.items():
                if candidate in result or candidate == plugin_id:
                    continue
                if any(dep in frontier for dep in manifest.requires_plugins):
                    if not attached_only or candidate in self.generations or candidate in self._pending_rollbacks:
                        result.add(candidate)
                    next_frontier.add(candidate)
            if not transitive:
                break
            frontier = next_frontier
        return result

    def _mark_suspended(self, plugin_id: str, dependency: str) -> None:
        record = self.first_party_records.get(plugin_id)
        if record is not None:
            suspended = set(record.config.get("suspended_by", []))
            suspended.add(dependency)
            record.config["suspended_by"] = sorted(suspended)
            return
        row = self.third_party_repository.get(plugin_id)
        if row is not None:
            config = dict(row.config_blob or {})
            suspended = set(config.get("suspended_by", []))
            suspended.add(dependency)
            config["suspended_by"] = sorted(suspended)
            self.third_party_repository.set_config(plugin_id, config)

    def _clear_suspended(self, plugin_id: str, dependency: str) -> bool:
        record = self._record(plugin_id)
        if record is None:
            return False
        suspended = set(record.config.get("suspended_by", []))
        was_suspended = dependency in suspended
        suspended.discard(dependency)
        if plugin_id in self.first_party_records:
            self.first_party_records[plugin_id].config["suspended_by"] = sorted(suspended)
        else:
            config = dict(record.config)
            config["suspended_by"] = sorted(suspended)
            self.third_party_repository.set_config(plugin_id, config)
        return was_suspended and not suspended

    def _attach_with_dependencies(self, plugin_id: str) -> str:
        if self._attachment is not None:
            return self._attach_native(plugin_id)
        if plugin_id in self._pending_rollbacks:
            return RuntimeStatus.ERROR
        from pal.packages.uninstall import removal_record
        if removal_record(self.runtime_root, plugin_id):
            self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_LOAD_FAILED, error="plugin uninstall is pending or completed")
            return RuntimeStatus.ERROR
        if plugin_id in self._attaching:
            self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_LOAD_FAILED, error=f"plugin dependency cycle at {plugin_id}")
            return RuntimeStatus.ERROR
        manifest = self.manifests.get(plugin_id)
        if manifest is None:
            return RuntimeStatus.NOT_FOUND
        self._attaching.add(plugin_id)
        try:
            for dependency in manifest.requires_plugins:
                record = self._record(dependency)
                if record is None or not record.enabled:
                    self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_LOAD_FAILED, error=f"dependency disabled or missing: {dependency}")
                    return RuntimeStatus.ERROR
                if dependency in self._pending_rollbacks or dependency not in self.generations:
                    status = self._attach_with_dependencies(dependency)
                    if status != RuntimeStatus.OK:
                        dependency_record = self._record(dependency)
                        detail = (
                            dependency_record.last_error
                            if dependency_record is not None
                            else str(status)
                        )
                        self._set_state(
                            plugin_id,
                            attached=False,
                            status=PLUGIN_STATUS_LOAD_FAILED,
                            error=f"dependency failed: {dependency}: {detail}",
                        )
                        return status
            if self._blocked_by(plugin_id):
                blocked = ", ".join(self._blocked_by(plugin_id))
                self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_LOAD_FAILED, error=f"blocked by: {blocked}")
                return RuntimeStatus.ERROR
            status = self._attach_plugin(plugin_id)
            if status == RuntimeStatus.OK:
                restore_errors = []
                for dependent in self._dependents_of(plugin_id, transitive=True, attached_only=False):
                    dependent_record = self._record(dependent)
                    if dependent_record and dependent_record.enabled and self._clear_suspended(dependent, plugin_id):
                        restored = self._attach_with_dependencies(dependent)
                        if restored != RuntimeStatus.OK:
                            failed = self._record(dependent)
                            restore_errors.append(f"{dependent}: {failed.last_error if failed else restored}")
                if restore_errors:
                    self._set_state(plugin_id, attached=True, status=PLUGIN_STATUS_ATTACHED,
                        error="Dependent restoration failed:\n" + "\n".join(restore_errors))
                    return RuntimeStatus.ERROR
            return status
        finally:
            self._attaching.discard(plugin_id)

    def _attach_native(self, plugin_id: str) -> str:
        coordinator = self._attachment
        assert coordinator is not None
        from pal.packages.uninstall import removal_record
        rollback = plugin_id in self._pending_rollbacks
        removal = not rollback and bool(removal_record(self.runtime_root, plugin_id))
        manifest = self.manifests.get(plugin_id)
        with coordinator.attempt(plugin_id, rollback, removal, manifest is not None,
                                 tuple(manifest.requires_plugins) if manifest is not None else ()) as step:
            while step.action is not AttachAction.DONE:
                action, target = step.action, step.target
                payload: Payload
                if action is AttachAction.PROBE_DEPENDENCY:
                    record = self._record(target)
                    payload = (record is not None, bool(record and record.enabled),
                               target in self.generations, target in self._pending_rollbacks)
                elif action in (AttachAction.ATTACH_DEPENDENCY, AttachAction.ATTACH_RESTORE):
                    status = self._attach_with_dependencies(target)
                    failed = self._record(target) if status != RuntimeStatus.OK else None
                    payload = callback_receipt(status, str(failed.last_error if failed is not None else status))
                elif action is AttachAction.BLOCKERS:
                    payload = self._blocked_by(target)
                elif action is AttachAction.ATTACH_SELF:
                    payload = callback_receipt(self._attach_plugin(target))
                elif action is AttachAction.LIST_RESTORE:
                    payload = tuple(self._dependents_of(target, transitive=True, attached_only=False))
                elif action is AttachAction.PROBE_RESTORE:
                    record = self._record(target)
                    payload = (record is not None, bool(record and record.enabled))
                elif action is AttachAction.CLEAR_SUSPENSION:
                    payload = self._clear_suspended(target, plugin_id)
                else:
                    raise RuntimeError("unknown native plugin attach effect")
                step = coordinator.settle(step, payload)
            if step.update is not AttachUpdate.NONE:
                attached = step.update is AttachUpdate.ATTACHED
                self._set_state(plugin_id, attached=attached,
                                status=PLUGIN_STATUS_ATTACHED if attached else PLUGIN_STATUS_LOAD_FAILED,
                                error=step.diagnostic)
            return step.status

    def _bind_generation(self, plugin_id: str, instance: object, scope: PluginScope,
                         handle: ModuleHandle) -> PluginGeneration:
        if self._membership is not None:
            return self._membership.bind_generation(plugin_id, instance, scope, handle)
        self._generation_counter += 1
        generation = PluginGeneration(self._generation_counter, instance, scope, handle)
        cast(dict[str, PluginGeneration], self.generations)[plugin_id] = generation
        return generation

    def _retain_rollback(self, plugin_id: str, rollback: Rollback) -> None:
        if self._membership is not None:
            self._membership.retain_rollback(plugin_id, rollback)
        else:
            cast(dict[str, Rollback], self._pending_rollbacks)[plugin_id] = rollback

    def _release_generation(self, plugin_id: str, generation: PluginGeneration) -> None:
        if self._membership is not None:
            self._membership.release_generation(plugin_id, generation)
        else:
            cast(dict[str, PluginGeneration], self.generations).pop(plugin_id)
            generation.release_membership()

    def _release_rollback(self, plugin_id: str, rollback: Rollback) -> None:
        if self._membership is not None:
            self._membership.release_rollback(plugin_id, rollback)
        else:
            cast(dict[str, Rollback], self._pending_rollbacks).pop(plugin_id)

    def _attach_plugin(self, plugin_id: str) -> str:
        if self._publication is not None:
            return self._attach_native_plugin(plugin_id)
        if plugin_id in self._pending_rollbacks:
            return RuntimeStatus.ERROR
        if plugin_id in self.generations:
            return RuntimeStatus.OK
        record = self._record(plugin_id)
        manifest = self.manifests.get(plugin_id)
        if record is None or manifest is None:
            return RuntimeStatus.NOT_FOUND
        if self.context.module_registry.get(manifest.module_id) is not None:
            self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_LOAD_FAILED,
                            error=f"module already registered: {manifest.module_id}")
            return RuntimeStatus.ERROR
        plugin_dir = Path(record.filesystem_path) if record.filesystem_path else None
        generation: PluginGeneration | None = None
        scope: PluginScope | None = None
        try:
            instance, start = self._load_plugin_instance(plugin_id, record, manifest, plugin_dir)
            scope = (PluginScope(self.context, plugin_id, registration=self.native_data.registration(), cleanup_stack=self.native_data.scope_cleanup())
                     if self.native_data is not None else PluginScope(self.context, plugin_id))
            handle = self._start_plugin_instance(start, scope, manifest)
            self.context.register_module(handle, publish_control=False)
            scope.registration.advance(RegistrationEvent.CLAIM, owns_registration=scope.owns_registration)
            self._install_plugin_channel(plugin_id, scope, handle, manifest)
            self._install_plugin_execution(scope, handle)
            scope.registration.advance(RegistrationEvent.PUBLISH, owns_registration=scope.owns_registration)
            self._restore_provider_refs(handle)
            self._restore_prompt_fragment_providers(handle)
            self._restore_event_sources(handle)
            self._restore_event_handlers(handle)
            self._publish_module_capabilities(handle.module_id)
            self._restore_control_action_handlers(handle)
            if handle.control_command_lease is not None:
                scope.defer(handle.control_command_lease.close)
            generation = self._bind_generation(plugin_id, instance, scope, handle)
            target = self.first_party_handles if record.source == PLUGIN_SOURCE_FIRST_PARTY else self.third_party_handles
            target[plugin_id] = handle
            self._bind_plugin_module(plugin_id, handle)
            self.context.module_publications.publish(handle)
            self.context.publish_module_observer(handle)
            scope.publish_core_subscriptions()
            self._set_state(plugin_id, attached=True, status=PLUGIN_STATUS_ATTACHED)
            scope.registration.advance(RegistrationEvent.COMMIT, owns_registration=scope.owns_registration)
            return RuntimeStatus.OK
        except (Exception, asyncio.CancelledError) as exc:
            errors = [exception_report(exc)]
            errors.extend(self._rollback_plugin_scope(plugin_id, scope, record))
            status = PLUGIN_STATUS_LOAD_FAILED
            if generation is None and len(errors) > 1:
                self._retain_rollback(plugin_id, (scope, replace(record, config=dict(record.config))))
                status = PLUGIN_STATUS_CLEANUP_FAILED
            if generation is not None and self.generations.get(plugin_id) is generation:
                # Replay/subscription callbacks need the staged generation in the
                # maps before commit. Release only this attempt's entries once
                # rollback has succeeded; real cleanup failures retain ownership
                # so detach can retry instead of losing live resources.
                if len(errors) > 1:
                    generation.retain_cleanup_failure(tuple(errors[1:]))
                    status = PLUGIN_STATUS_CLEANUP_FAILED
                else:
                    self._release_generation(plugin_id, generation)
                    for handles in (self.first_party_handles, self.third_party_handles):
                        if handles.get(plugin_id) is generation.handle:
                            handles.pop(plugin_id)
            self._set_state(plugin_id, attached=False, status=status, error="\n".join(errors))
            if isinstance(exc, asyncio.CancelledError):
                raise
            return RuntimeStatus.ERROR

    def _load_plugin_instance(self, plugin_id: str, record: PluginRecord,
                              manifest: PluginManifest, plugin_dir: Path | None) -> tuple[object, Callable[[PluginScope], Any]]:
        if record.source == PLUGIN_SOURCE_THIRD_PARTY:
            if plugin_dir is None or not plugin_dir.exists():
                raise FileNotFoundError(f"plugin directory not found: {plugin_dir}")
            if str(plugin_dir) not in sys.path:
                sys.path.insert(0, str(plugin_dir))
        self._drop_plugin_import_cache(
            record.entrypoint,
            plugin_id=plugin_id,
            first_party=record.source == PLUGIN_SOURCE_FIRST_PARTY,
            extra_prefixes=_record_reload_prefixes(record),
            plugin_dir=plugin_dir if record.source == PLUGIN_SOURCE_THIRD_PARTY else None,
        )
        instance: object
        if manifest.legacy_channel:
            from pal.channel.plugin import LegacyChannelPlugin
            instance = LegacyChannelPlugin(manifest)
        else:
            module = importlib.import_module(record.entrypoint)
            factory = getattr(module, "build_plugin")
            instance = self._call_plugin_factory(factory, plugin_dir=plugin_dir)
        start = getattr(instance, "start", None)
        if not callable(start) or callable(getattr(instance, "register_with_core", None)):
            raise TypeError("plugin must implement raii.v1 start(scope) and must not expose register_with_core")
        return instance, start

    def _start_plugin_instance(self, start: Callable[[PluginScope], Any], scope: PluginScope,
                               manifest: PluginManifest) -> ModuleHandle:
        handle = start(scope)
        if inspect.isawaitable(handle):
            handle = _run_awaitable(handle)
        if not isinstance(handle, ModuleHandle):
            raise TypeError("plugin start(scope) must return ModuleHandle")
        if scope.handle is not None and scope.handle is not handle:
            raise ValueError("plugin returned a different handle than it staged")
        if handle.module_id != manifest.module_id:
            raise ValueError(f"manifest module_id {manifest.module_id!r} != handle {handle.module_id!r}")
        scope.handle = handle
        scope.absorb_handle_cleanups(handle)
        handle.mounted = True
        handle.degraded = False
        return handle

    def _install_plugin_channel(self, plugin_id: str, scope: PluginScope, handle: ModuleHandle,
                                manifest: PluginManifest) -> None:
        if handle.channel_extension is not None:
            manager = self.context.require_port("channel:provider_manager")
            manager.plugin_host = self
            scope.defer(handle.channel_extension.close)
            handle.channel_extension.install(manager, plugin_id, manifest)
        elif manifest.channel_endpoint_types or manifest.legacy_channel:
            raise ValueError("channel plugin must return a channel_extension")

    def _install_plugin_execution(self, scope: PluginScope, handle: ModuleHandle) -> None:
        if handle.execution_extension is not None:
            scope.defer(lambda: self.context.execution_runtime.uninstall(self.context, handle))
            self.context.execution_runtime.install(handle.execution_extension, self.context, handle)

    def _attach_native_plugin(self, plugin_id: str) -> str:
        """Invoke only the physical callback selected by the native owner."""
        coordinator, membership, data = self._publication, self._membership, self.native_data
        assert coordinator is not None and membership is not None and data is not None
        kind, _, _ = membership.binding(plugin_id)
        record = self._record(plugin_id) if kind is MembershipKind.VACANT else None
        manifest = self.manifests.get(plugin_id) if kind is MembershipKind.VACANT else None
        module_id = manifest.module_id if manifest is not None else ""
        conflict = bool(record is not None and manifest is not None
                        and self.context.module_registry.get(module_id) is not None)
        plugin_dir = Path(record.filesystem_path) if record and record.filesystem_path else None
        instance: object = None
        start: Callable[[PluginScope], Any] | None = None
        scope: PluginScope | None = None
        handle: ModuleHandle | None = None
        generation: PluginGeneration | None = None
        retained: Rollback | None = None
        primary: BaseException | None = None
        secondary: BaseException | None = None
        with coordinator.attempt(plugin_id, module_id, kind is MembershipKind.ROLLBACK,
                                 kind is MembershipKind.GENERATION, record is not None,
                                 manifest is not None, conflict) as step:
            while step.action is not PublicationAction.DONE:
                action = step.action
                if step.target != plugin_id or record is None or manifest is None:
                    raise RuntimeError("native plugin publication target changed")
                if step.sequence == 1:
                    coordinator.pin_effect(step, (record, manifest))
                if PublicationAction.BIND_HANDLES <= action <= PublicationAction.COMMIT:
                    actual_kind, actual_ticket, actual = membership.binding(plugin_id)
                    if (actual_kind is not MembershipKind.GENERATION or actual is not generation
                            or actual_ticket != step.membership):
                        raise RuntimeError("native plugin publication generation changed")
                payload: PublicationPayload
                try:
                    if action is PublicationAction.LOAD:
                        instance, start = self._load_plugin_instance(plugin_id, record, manifest, plugin_dir)
                        coordinator.pin_effect(step, (instance, start))
                    elif action is PublicationAction.CREATE_SCOPE:
                        scope = PluginScope(self.context, plugin_id, registration=data.registration(),
                                            cleanup_stack=data.scope_cleanup())
                        coordinator.pin_effect(step, scope)
                    elif action is PublicationAction.START_PLUGIN:
                        assert scope is not None and start is not None
                        handle = self._start_plugin_instance(start, scope, manifest)
                    elif action is PublicationAction.REGISTER_MODULE:
                        assert handle is not None
                        self.context.register_module(handle, publish_control=False)
                    elif action is PublicationAction.CLAIM:
                        assert scope is not None
                        scope.registration.advance(RegistrationEvent.CLAIM, owns_registration=scope.owns_registration)
                    elif action is PublicationAction.INSTALL_CHANNEL:
                        assert scope is not None and handle is not None
                        self._install_plugin_channel(plugin_id, scope, handle, manifest)
                    elif action is PublicationAction.INSTALL_EXECUTION:
                        assert scope is not None and handle is not None
                        self._install_plugin_execution(scope, handle)
                    elif action is PublicationAction.MARK_PUBLISH:
                        assert scope is not None
                        scope.registration.advance(RegistrationEvent.PUBLISH, owns_registration=scope.owns_registration)
                    elif action is PublicationAction.PROVIDER_REFS:
                        assert handle is not None
                        self._restore_provider_refs(handle)
                    elif action is PublicationAction.PROMPT_FRAGMENTS:
                        assert handle is not None
                        self._restore_prompt_fragment_providers(handle)
                    elif action is PublicationAction.EVENT_SOURCES:
                        assert handle is not None
                        self._restore_event_sources(handle)
                    elif action is PublicationAction.EVENT_HANDLERS:
                        assert handle is not None
                        self._restore_event_handlers(handle)
                    elif action is PublicationAction.MODULE_CAPABILITIES:
                        assert handle is not None
                        self._publish_module_capabilities(handle.module_id)
                    elif action is PublicationAction.CONTROL_HANDLERS:
                        assert handle is not None
                        self._restore_control_action_handlers(handle)
                    elif action is PublicationAction.DEFER_CONTROL:
                        assert scope is not None and handle is not None
                        if handle.control_command_lease is not None:
                            scope.defer(handle.control_command_lease.close)
                    elif action is PublicationAction.BIND_GENERATION:
                        assert scope is not None and handle is not None
                        generation = self._bind_generation(plugin_id, instance, scope, handle)
                    elif action is PublicationAction.BIND_HANDLES:
                        assert handle is not None
                        target = self.first_party_handles if record.source == PLUGIN_SOURCE_FIRST_PARTY else self.third_party_handles
                        target[plugin_id] = handle
                        self._bind_plugin_module(plugin_id, handle)
                    elif action is PublicationAction.PUBLISH_MODULE:
                        assert handle is not None
                        self.context.module_publications.publish(handle)
                    elif action is PublicationAction.OBSERVER:
                        assert handle is not None
                        self.context.publish_module_observer(handle)
                    elif action is PublicationAction.SUBSCRIPTIONS:
                        assert scope is not None
                        scope.publish_core_subscriptions()
                    elif action is PublicationAction.SET_ATTACHED:
                        self._set_state(plugin_id, attached=True, status=PLUGIN_STATUS_ATTACHED)
                    elif action is PublicationAction.COMMIT:
                        assert scope is not None
                        scope.registration.advance(RegistrationEvent.COMMIT, owns_registration=scope.owns_registration)
                    elif action is PublicationAction.ROLLBACK:
                        errors = tuple(self._rollback_plugin_scope(plugin_id, scope, record))
                    elif action is PublicationAction.RETAIN_ROLLBACK:
                        if membership.binding(plugin_id)[0] is not MembershipKind.VACANT:
                            raise RuntimeError("native publication rollback slot changed")
                        retained = (scope, replace(record, config=dict(record.config)))
                        self._retain_rollback(plugin_id, retained)
                    elif action in (PublicationAction.RETAIN_GENERATION, PublicationAction.RELEASE_GENERATION):
                        actual_kind, actual_ticket, actual = membership.binding(plugin_id)
                        if (generation is None or actual_kind is not MembershipKind.GENERATION
                                or actual is not generation or actual_ticket != step.membership):
                            raise RuntimeError("native publication cleanup generation changed")
                        if action is PublicationAction.RETAIN_GENERATION:
                            generation.retain_cleanup_failure(step.errors)
                        else:
                            self._release_generation(plugin_id, generation)
                            for handles in (self.first_party_handles, self.third_party_handles):
                                if handles.get(plugin_id) is generation.handle:
                                    handles.pop(plugin_id)
                    elif action is PublicationAction.PUBLISH_FAILURE:
                        actual_kind, _, actual = membership.binding(plugin_id)
                        if ((actual_kind is MembershipKind.GENERATION and actual is not generation)
                                or (actual_kind is MembershipKind.ROLLBACK and actual is not retained)):
                            raise RuntimeError("native publication failure slot changed")
                        self._set_state(plugin_id, attached=False,
                                        status=PLUGIN_STATUS_CLEANUP_FAILED if step.record_state is RecordState.CLEANUP_FAILED else PLUGIN_STATUS_LOAD_FAILED,
                                        error=step.diagnostic)
                    else:
                        raise RuntimeError("unknown native plugin publication effect")
                except (Exception, asyncio.CancelledError) as failure:
                    if action < PublicationAction.ROLLBACK:
                        primary = failure
                    else:
                        secondary = failure
                    if action is PublicationAction.BIND_GENERATION:
                        # The returned callback may have already claimed the
                        # slot. Unknown membership is not a failed clean claim.
                        if membership.binding(plugin_id)[0] is not MembershipKind.VACANT:
                            failure.add_note("native plugin publication generation claim remains unconfirmed")
                            raise
                        payload = bound_receipt(RuntimeStatus.ERROR, 0, exception_report(failure))
                    else:
                        payload = batch_receipt(RuntimeStatus.ERROR, exception_report(failure))
                else:
                    if action is PublicationAction.BIND_GENERATION:
                        actual_kind, actual_ticket, actual = membership.binding(plugin_id)
                        if (actual_kind is not MembershipKind.GENERATION or actual is not generation
                                or actual_ticket <= 0):
                            raise RuntimeError("native plugin publication generation claim mismatch")
                        payload = bound_receipt(RuntimeStatus.OK, actual_ticket)
                    elif action is PublicationAction.ROLLBACK:
                        actual_kind, actual_ticket, actual = membership.binding(plugin_id)
                        exact = actual_kind is MembershipKind.GENERATION and actual is generation
                        payload = errors, actual_ticket if exact else 0
                    else:
                        payload = batch_receipt(RuntimeStatus.OK)
                try:
                    step = coordinator.settle(step, payload)
                except Exception as settlement:
                    pending_failure = secondary or primary
                    if pending_failure is not None:
                        pending_failure.add_note(f"native plugin publication settlement failed: {settlement}")
                        raise pending_failure
                    raise
            if step.result is PublicationResult.PROPAGATE:
                if secondary is not None:
                    raise secondary
                raise RuntimeError(step.diagnostic)
            if step.result is not PublicationResult.COMPLETE:
                raise RuntimeError("unknown native plugin publication terminal receipt")
            if isinstance(primary, asyncio.CancelledError):
                raise primary
            return step.status

    def _rollback_plugin_scope(self, plugin_id: str, scope: PluginScope | None,
                               record: PluginRecord) -> list[str]:
        if self._scope_rollback is not None:
            return self._rollback_native_scope(plugin_id, scope, record)
        errors: list[str] = []
        if scope is not None:
            candidate = scope.handle
            if candidate is not None:
                candidate.mounted = False
                scope.absorb_handle_cleanups(candidate)
            try:
                scope.begin_retirement()
            except (Exception, asyncio.CancelledError) as exc:
                return ["Registration retirement failed:\n" + exception_report(exc)]
            if scope.registration.phase is RegistrationPhase.WITHDRAWING:
                assert candidate is not None
                try:
                    self.context.execution_runtime.revoke_subtree_admission(candidate)
                    self.context.execution_runtime.unmount_subtree(candidate)
                    self._withdraw_generation_surface(candidate)
                    self.context.unregister_module(candidate)
                    scope.registration.advance(RegistrationEvent.WITHDRAW, owns_registration=scope.owns_registration)
                except (Exception, asyncio.CancelledError) as exc:
                    # Entry revocation does not depend on registry compilation.
                    # Keep resources alive until all other published callbacks
                    # are removed, and keep the handle available for that retry.
                    return ["Rollback failed:\n" + exception_report(exc)]
            errors.extend(scope.close())
            if errors:
                return errors
        try:
            self._drop_plugin_import_cache(
                record.entrypoint, plugin_id=plugin_id,
                first_party=record.source == PLUGIN_SOURCE_FIRST_PARTY,
                extra_prefixes=_record_reload_prefixes(record),
                plugin_dir=(Path(record.filesystem_path) if record.source == PLUGIN_SOURCE_THIRD_PARTY
                            and record.filesystem_path else None),
            )
        except Exception as exc:
            errors.append("Import cleanup failed:\n" + exception_report(exc))
        if not errors and scope is not None and scope.registration.phase is RegistrationPhase.CLEANING:
            scope.registration.advance(RegistrationEvent.CLOSE, owns_registration=scope.owns_registration)
        return errors

    def _rollback_native_scope(self, plugin_id: str, scope: PluginScope | None,
                               record: PluginRecord) -> list[str]:
        coordinator = self._scope_rollback
        assert coordinator is not None
        candidate = scope.handle if scope is not None else None
        runtime = self.context.execution_runtime
        primary: BaseException | None = None
        withdrawal = (RollbackAction.REVOKE, RollbackAction.UNMOUNT, RollbackAction.WITHDRAW_SURFACE,
                      RollbackAction.UNREGISTER, RollbackAction.MARK_WITHDRAWN)
        with coordinator.attempt(plugin_id, scope is not None, candidate is not None) as step:
            while step.action is not RollbackAction.DONE:
                action, target = step.action, step.target
                if target != plugin_id or (scope is not None and scope.handle is not candidate):
                    raise RuntimeError("native plugin scope rollback binding changed")
                payload: ScopeRollbackPayload
                if action is RollbackAction.BEGIN_RETIREMENT:
                    assert scope is not None
                    try:
                        scope.begin_retirement()
                    except (Exception, asyncio.CancelledError) as failure:
                        payload = phase_receipt(RuntimeStatus.ERROR, RegistrationPhase.PREPARING, exception_report(failure))
                    else:
                        payload = phase_receipt(RuntimeStatus.OK, scope.registration.phase)
                elif action is RollbackAction.INSPECT_REGISTRATION:
                    assert scope is not None
                    try:
                        payload = phase_receipt(RuntimeStatus.OK, scope.registration.phase)
                    except Exception as failure:
                        primary = failure
                        payload = phase_receipt(RuntimeStatus.ERROR, RegistrationPhase.PREPARING, exception_report(failure))
                else:
                    try:
                        if action is RollbackAction.PREPARE:
                            assert scope is not None and candidate is not None
                            candidate.mounted = False
                            scope.absorb_handle_cleanups(candidate)
                        elif action is RollbackAction.REVOKE:
                            assert candidate is not None
                            runtime.revoke_subtree_admission(candidate)
                        elif action is RollbackAction.UNMOUNT:
                            assert candidate is not None
                            runtime.unmount_subtree(candidate)
                        elif action is RollbackAction.WITHDRAW_SURFACE:
                            assert candidate is not None
                            self._withdraw_generation_surface(candidate)
                        elif action is RollbackAction.UNREGISTER:
                            assert candidate is not None
                            self.context.unregister_module(candidate)
                        elif action is RollbackAction.MARK_WITHDRAWN:
                            assert scope is not None
                            scope.registration.advance(RegistrationEvent.WITHDRAW, owns_registration=scope.owns_registration)
                        elif action is RollbackAction.DROP_IMPORT:
                            self._drop_plugin_import_cache(
                                record.entrypoint, plugin_id=target,
                                first_party=record.source == PLUGIN_SOURCE_FIRST_PARTY,
                                extra_prefixes=_record_reload_prefixes(record),
                                plugin_dir=(Path(record.filesystem_path) if record.source == PLUGIN_SOURCE_THIRD_PARTY
                                            and record.filesystem_path else None),
                            )
                        elif action is RollbackAction.CLOSE_REGISTRATION:
                            assert scope is not None
                            scope.registration.advance(RegistrationEvent.CLOSE, owns_registration=scope.owns_registration)
                        elif action is not RollbackAction.CLOSE_STACK:
                            raise RuntimeError("unknown native plugin scope rollback effect")
                        if action is RollbackAction.CLOSE_STACK:
                            assert scope is not None
                            payload = tuple(scope.close())
                        else:
                            payload = batch_receipt(RuntimeStatus.OK)
                    except (Exception, asyncio.CancelledError) as failure:
                        if isinstance(failure, asyncio.CancelledError) and action not in withdrawal:
                            raise
                        if action not in withdrawal and action is not RollbackAction.DROP_IMPORT:
                            primary = failure
                        payload = batch_receipt(RuntimeStatus.ERROR, exception_report(failure))
                try:
                    step = coordinator.settle(step, payload)
                except Exception as settlement:
                    if primary is not None:
                        primary.add_note(f"native plugin scope rollback settlement failed: {settlement}")
                        raise primary
                    raise
            if step.result is ScopeRollbackResult.PROPAGATE:
                if primary is not None:
                    raise primary
                raise RuntimeError(step.diagnostic)
            if step.result is not ScopeRollbackResult.COMPLETE:
                raise RuntimeError("unknown native plugin scope rollback terminal receipt")
            return list(step.errors)

    def _withdraw_generation_surface(self, handle: ModuleHandle) -> None:
        if self.context.module_registry.get(handle.module_id) is not handle:
            return
        self.context.withdraw_module_control(handle)
        self.context.module_publications.unsubscribe(handle)
        self.context.withdraw_module_capabilities(handle)
        self.context.prompt_fragment_registry.unregister_module(handle.module_id)
        self.context.event_source_registry.detach_module(handle.module_id, expected_sources=handle.event_sources)
        self.context.event_handler_registry.detach_module(handle.module_id, expected_owner=handle)
        for provider_id in list(handle.provider_refs):
            self.context.execution_runtime.unregister_provider_ref(
                provider_id, expected=handle.ports[f"provider:{provider_id}"])
        if handle.l3_provider is not None:
            self.context.require_port("memory:memory").unregister_l3_provider(handle.l3_provider)
        handle.mounted = False

    def withdraw_tool_entries(self, plugin_id: str) -> tuple[tuple[str, PluginGeneration], ...]:
        """Preflight and withdraw entry points, retaining all cleanup ownership."""
        affected = self._dependents_of(plugin_id, transitive=True, attached_only=True)
        ordered = [*reversed(self._topological_subset(affected)), plugin_id]
        captured = tuple((name, self.generations[name]) for name in ordered if name in self.generations)
        runtime = self.context.execution_runtime
        for _, generation in captured:
            generation.handle.background_work.check_idle()
            runtime.check_detach(generation.handle)
        # No gate wait under the registry lock. The runtime validates each
        # exact mount authority before one atomic dependency-closure withdrawal.
        runtime.unmount_subtrees(tuple(
            generation.handle for name, generation in captured
            if self.generations.get(name) is generation
        ))
        try:
            for _, generation in captured:
                self.context.module_publications.withdraw(generation.handle)
        except BaseException:
            self.restore_tool_entries(captured)
            raise
        return captured

    def restore_tool_entries(self, captured: tuple[tuple[str, PluginGeneration], ...]) -> None:
        """Restore untouched owners only; failed cleanup stays unpublished."""
        runtime = self.context.execution_runtime
        for name, generation in reversed(captured):
            with runtime._registry_lock:
                handle = generation.handle
                record = self._record(name)
                subtree = handle.mounted_subtree
                if (self.generations.get(name) is not generation or generation.cleanup_started
                        or generation.cleanup_errors or not handle.mounted
                        or record is None or not record.attached or subtree is None or subtree.mounted):
                    continue
                if subtree.module_id not in runtime.registry_generation.mounted_subtrees:
                    runtime.mount_subtree(handle)
            self.context.module_publications.publish(handle)

    def _detach_generation(self, plugin_id: str) -> str:
        if self._retirement is not None:
            return self._detach_native_generation(plugin_id)
        pending = self._pending_rollbacks.get(plugin_id)
        if pending is not None:
            errors = self._rollback_plugin_scope(plugin_id, *pending)
            if errors:
                self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_CLEANUP_FAILED,
                                error="\n".join(errors))
                return RuntimeStatus.ERROR
            self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_DETACHED)
            self._release_rollback(plugin_id, pending)
            return RuntimeStatus.OK
        generation = self.generations.get(plugin_id)
        record = self._record(plugin_id)
        if generation is None:
            if record is not None:
                self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_DETACHED)
                return RuntimeStatus.OK
            return RuntimeStatus.NOT_FOUND
        if generation.cleanup_started:
            assert record is not None
            errors = self._rollback_plugin_scope(plugin_id, generation.scope, record)
            if errors:
                generation.retain_cleanup_failure(tuple(errors))
                self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_CLEANUP_FAILED,
                                error="\n".join(errors))
                return RuntimeStatus.ERROR
            self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_DETACHED)
            self._release_generation(plugin_id, generation)
            self.first_party_handles.pop(plugin_id, None)
            self.third_party_handles.pop(plugin_id, None)
            return RuntimeStatus.OK
        handle = generation.handle
        try:
            handle.background_work.retire()
            self.context.execution_runtime.check_detach(handle)
        except Exception as exc:
            handle.background_work.resume()
            self._set_state(plugin_id, attached=True, status=PLUGIN_STATUS_ATTACHED, error=exception_report(exc))
            return RuntimeStatus.ERROR
        # Publication withdrawal is still reversible. Do not start resource
        # cleanup if compilation/withdrawal itself fails.
        try:
            self.context.execution_runtime.unmount_subtree(handle)
        except Exception as exc:
            handle.background_work.resume()
            self._set_state(plugin_id, attached=True, status=PLUGIN_STATUS_ATTACHED, error=exception_report(exc))
            return RuntimeStatus.ERROR
        with self.context.execution_runtime._registry_lock:
            generation.begin_cleanup()
            handle.mounted = False
        # This is the logical unload commit. Arbitrary RAII callbacks can have
        # irreversible effects; after this point failures retain cleanup ownership
        # and never republish a potentially half-closed generation.
        self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_DETACHED)
        assert record is not None
        errors = self._rollback_plugin_scope(plugin_id, generation.scope, record)
        if errors:
            generation.retain_cleanup_failure(tuple(errors))
            self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_CLEANUP_FAILED, error="; ".join(errors))
            return RuntimeStatus.ERROR
        try:
            self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_DETACHED)
            self._release_generation(plugin_id, generation)
            self.first_party_handles.pop(plugin_id, None)
            self.third_party_handles.pop(plugin_id, None)
            return RuntimeStatus.OK
        except Exception as exc:
            self._set_state(plugin_id, attached=False, status=PLUGIN_STATUS_CLEANUP_FAILED, error=exception_report(exc))
            return RuntimeStatus.ERROR

    def _detach_native_generation(self, plugin_id: str) -> str:
        coordinator, membership = self._retirement, self._membership
        assert coordinator is not None and membership is not None
        kind, ticket, binding = membership.binding(plugin_id)
        member = RetirementMember(int(kind))
        generation = binding if isinstance(binding, PluginGeneration) else None
        rollback = binding if isinstance(binding, tuple) else None
        record = None if rollback is not None else self._record(plugin_id)
        primary: Exception | None = None
        runtime = self.context.execution_runtime
        with coordinator.attempt(plugin_id, member, ticket, record is not None,
                                 bool(generation and generation.cleanup_started)) as step:
            while step.action is not RetirementAction.DONE:
                action, target = step.action, step.target
                # A continuation never acquires a replacement by name.
                observed_kind, observed_ticket, observed_binding = membership.binding(target)
                if (target != plugin_id or step.member != member or step.membership != ticket
                        or observed_kind != kind or observed_ticket != ticket or observed_binding is not binding):
                    failure = RuntimeError("native plugin retirement membership changed")
                    if primary is not None:
                        primary.add_note(str(failure))
                        raise primary
                    raise failure
                payload: RetirementPayload
                try:
                    if action is RetirementAction.PREFLIGHT:
                        assert generation is not None
                        generation.handle.background_work.retire()
                        runtime.check_detach(generation.handle)
                    elif action is RetirementAction.WITHDRAW:
                        assert generation is not None
                        runtime.unmount_subtree(generation.handle)
                    elif action is RetirementAction.RESUME:
                        assert generation is not None
                        generation.handle.background_work.resume()
                    elif action is RetirementAction.COMMIT:
                        assert generation is not None
                        with runtime._registry_lock:
                            generation.begin_cleanup()
                            generation.handle.mounted = False
                    elif action is RetirementAction.MARK_DETACHED:
                        self._set_state(target, attached=False, status=PLUGIN_STATUS_DETACHED)
                    elif action is RetirementAction.RETAIN_FAILURE:
                        assert generation is not None
                        generation.retain_cleanup_failure(step.errors)
                    elif action is RetirementAction.PUBLISH_ATTACHED_ERROR:
                        self._set_state(target, attached=True, status=PLUGIN_STATUS_ATTACHED, error=step.diagnostic)
                    elif action is RetirementAction.PUBLISH_CLEANUP_FAILED:
                        self._set_state(target, attached=False, status=PLUGIN_STATUS_CLEANUP_FAILED, error=step.diagnostic)
                    elif action is RetirementAction.FINALIZE:
                        self._set_state(target, attached=False, status=PLUGIN_STATUS_DETACHED)
                        if rollback is not None:
                            self._release_rollback(target, rollback)
                        else:
                            assert generation is not None
                            self._release_generation(target, generation)
                            for handles in (self.first_party_handles, self.third_party_handles):
                                if handles.get(target) is generation.handle:
                                    handles.pop(target)
                    elif action is not RetirementAction.CLEANUP:
                        raise RuntimeError("unknown native plugin retirement effect")
                    if action is RetirementAction.CLEANUP:
                        if rollback is not None:
                            payload = tuple(self._rollback_plugin_scope(target, *rollback))
                        else:
                            assert record is not None and generation is not None
                            payload = tuple(self._rollback_plugin_scope(target, generation.scope, record))
                    else:
                        payload = batch_receipt(RuntimeStatus.OK)
                except Exception as failure:
                    # Pre-commit reversible failures are ordinary refusal
                    # receipts. Other exceptions retain their original error.
                    if action not in (RetirementAction.PREFLIGHT, RetirementAction.WITHDRAW):
                        if primary is None:
                            primary = failure
                        else:
                            primary.add_note(f"native plugin retirement effect failed: {failure}")
                    payload = batch_receipt(RuntimeStatus.ERROR, exception_report(failure))
                try:
                    step = coordinator.settle(step, payload)
                except Exception as settlement:
                    if primary is not None:
                        primary.add_note(f"native plugin retirement settlement failed: {settlement}")
                        raise primary
                    raise
            if step.result is RetirementResult.PROPAGATE:
                if primary is not None:
                    raise primary
                raise RuntimeError(step.diagnostic)
            if step.result is not RetirementResult.OPERATION:
                raise RuntimeError("unknown native plugin retirement terminal receipt")
            return step.status

    def _bind_plugin_module(self, plugin_id: str, handle: ModuleHandle) -> None:
        module_id = str(handle.module_id)
        record = self.first_party_records.get(plugin_id)
        previous_module_id = str(record.module_id) if record is not None and record.module_id else None
        if previous_module_id and previous_module_id != module_id:
            self.module_to_plugin.pop(previous_module_id, None)
        for existing_module_id, existing_plugin_id in list(self.module_to_plugin.items()):
            if existing_plugin_id == plugin_id and existing_module_id != module_id:
                self.module_to_plugin.pop(existing_module_id, None)
        self.module_to_plugin[module_id] = plugin_id
        if record is not None:
            record.module_id = module_id
        self.context.lifecycle_owner_registry.bind_module(module_id, self.owner_id)

    def _owner_result(
        self,
        module_id: str,
        plugin_id: str,
        result: dict[str, Any],
        *,
        fresh_instance: bool,
    ) -> ModuleLifecycleOwnerResult:
        status = str(result.get("status") or RuntimeStatus.ERROR)
        return ModuleLifecycleOwnerResult(
            status=status,
            module_id=module_id,
            owner_id=self.owner_id,
            fresh_instance=fresh_instance and status == RuntimeStatus.OK,
            reload_modules=self._reload_modules_for_plugin(plugin_id),
            error=str(result.get("error") or result.get("last_error") or "") or None,
            payload={"plugin_id": plugin_id, "plugin_result": dict(result)},
        )

    def _reload_modules_for_plugin(self, plugin_id: str) -> tuple[str, ...]:
        record = self.first_party_records.get(plugin_id)
        if record is not None:
            return _record_reload_prefixes(record)
        row = self.third_party_repository.get(plugin_id)
        if row is None or not isinstance(row.config_blob, dict):
            return ()
        configured = row.config_blob.get("reload_modules")
        if not isinstance(configured, list | tuple):
            return ()
        return tuple(dict.fromkeys(str(item).strip() for item in configured if str(item).strip()))

    def _drop_plugin_import_cache(
        self,
        entrypoint: str,
        *,
        plugin_id: str,
        first_party: bool,
        extra_prefixes: tuple[str, ...] = (),
        plugin_dir: Path | None = None,
    ) -> None:
        importlib.invalidate_caches()
        prefixes = _module_cache_prefixes(
            entrypoint,
            plugin_id=plugin_id,
            first_party=first_party,
            extra_prefixes=extra_prefixes,
        )
        root = plugin_dir.resolve() if plugin_dir is not None else None
        for module_name in list(sys.modules):
            if any(module_name == prefix or module_name.startswith(f"{prefix}.") for prefix in prefixes):
                sys.modules.pop(module_name, None)
                continue
            if root is not None and _module_loaded_from(module_name, root):
                sys.modules.pop(module_name, None)

    # --- factory ---

    def _call_plugin_factory(self, factory: PluginFactory, *, plugin_dir: Path | None = None) -> FirstPartyPluginBundle:
        build_context = PluginBuildContext(
            runtime_root=self.runtime_root,
            services=dict(self.services),
            plugin_dir=plugin_dir,
            environment=installed_environment(plugin_dir),
        )
        return factory(context=build_context)

    def _restore_control_action_handlers(self, handle: ModuleHandle) -> None:
        self.context.publish_module_control(handle)

    # --- capability management ---

    def _publish_module_capabilities(self, module_id: str) -> list[str]:
        return self.context.publish_module_capabilities(self.context.module_registry.require(module_id), notify=False)

    def _restore_provider_refs(self, handle: ModuleHandle) -> None:
        for provider_id in handle.provider_refs:
            provider = handle.ports.get(f"provider:{provider_id}")
            self.context.execution_runtime.register_provider_ref(provider_id, provider, owner_id=handle.module_id)

    def _restore_prompt_fragment_providers(self, handle: ModuleHandle) -> None:
        for provider in handle.prompt_fragment_providers:
            self.context.prompt_fragment_registry.register(provider)

    def _restore_event_sources(self, handle: ModuleHandle) -> None:
        for source in handle.event_sources:
            self.context.event_source_registry.attach(handle.module_id, source)

    def _restore_event_handlers(self, handle: ModuleHandle) -> None:
        for event_kind, handlers in handle.event_handlers.items():
            for handler in handlers:
                self.context.event_handler_registry.register(event_kind, handler, owner=handle, module_id=handle.module_id)


def _plugin_disabled_result(plugin_id: str) -> dict[str, Any]:
    return {
        "status": RuntimeStatus.FORBIDDEN,
        "plugin_id": plugin_id,
        "enabled": False,
        "attached": False,
        "reason": "plugin_disabled",
        "summary": f"plugin is disabled: {plugin_id}",
        "next_action": "manage_plugin",
        "next_arguments": {"name": plugin_id, "operation": "enable"},
        "recoverable": True,
        "hint": f"Call manage_plugin operation=enable with name={plugin_id} to enable and attach it.",
    }
