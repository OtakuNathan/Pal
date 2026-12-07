from __future__ import annotations

import hashlib
import inspect
import json
from dataclasses import dataclass
from typing import Any, Awaitable, Mapping, Protocol, Sequence

from pal.core.native_resident_manifest import NativeResidentManifest, SnapshotOperation, SnapshotAction

from pal.memory.persistence.journal_wire import interrupt_active_resident_turns as interrupt_active_resident_turns

from pal.memory.persistence.contracts import (
    RUNTIME_SNAPSHOT_SCHEMA_VERSION as RUNTIME_SNAPSHOT_SCHEMA_VERSION,
    RuntimeSnapshotIdentity as RuntimeSnapshotIdentity,
    NativeRecoveryHistory, HistoryCursor, NativeHistoryCapture, NativeArchiveRows, NativeArchiveCapture, NativeResetArchiveCapture,
    NativeCheckpointShell, SnapshotModuleContribution,
    validate_runtime_snapshot as validate_runtime_snapshot,
)


class RuntimeStatePort(Protocol):
    module_id: str
    schema_version: str
    state_order: int
    readable_schema_versions: tuple[str, ...]

    def snapshot_state(self) -> Mapping[str, Any] | Awaitable[Mapping[str, Any]]:
        ...

    def prepare_restore_state(self, payload: Mapping[str, Any]) -> Any | Awaitable[Any]:
        ...

    def install_prepared_state(self, prepared: Any) -> None | Awaitable[None]:
        ...

    def finish_restore_state(self, ports: Sequence[RuntimeStatePort]) -> None | Awaitable[None]:
        ...

    def reset_state(self, reason: str) -> None | Awaitable[None]:
        ...


@dataclass
class RuntimeSnapshotCoordinator:
    module_registry: Any
    native_manifest: NativeResidentManifest | None = None

    async def snapshot(self, identity: RuntimeSnapshotIdentity) -> dict[str, Any]:
        snapshot, _, _, _ = await self._snapshot(identity, None)
        return snapshot.portable_snapshot()

    async def snapshot_archive(self, identity: RuntimeSnapshotIdentity) -> tuple[dict[str, Any], NativeArchiveRows | None]:
        snapshot, _, rows, _ = await self._snapshot(identity, None, archive=True)
        return snapshot.portable_snapshot(), rows

    async def snapshot_native_history(self, identity: RuntimeSnapshotIdentity, prior: HistoryCursor) -> tuple[NativeCheckpointShell, NativeHistoryCapture]:
        snapshot, capture, _, _ = await self._snapshot(identity, prior)
        if capture is None:
            raise RuntimeError("native checkpoint requires the memory state owner")
        return snapshot, capture

    async def snapshot_native_archive(self, identity: RuntimeSnapshotIdentity, prior: HistoryCursor) -> tuple[NativeCheckpointShell, NativeArchiveCapture]:
        snapshot, capture, rows, _ = await self._snapshot(identity, prior, archive=True)
        if capture is None or rows is None:
            raise RuntimeError("native archive checkpoint requires the memory state owner")
        return snapshot, NativeArchiveCapture(capture, rows)

    async def snapshot_reset_archive(self, identity: RuntimeSnapshotIdentity, operation: str, timezone: str) -> tuple[dict[str, Any], NativeResetArchiveCapture | None]:
        snapshot, _, _, prepared = await self._snapshot(identity, None, reset_archive=(operation, timezone))
        return snapshot.portable_snapshot(), prepared

    async def _snapshot(self, identity: RuntimeSnapshotIdentity, prior: HistoryCursor | None, *, archive: bool = False,
                        reset_archive: tuple[str, str] | None = None) -> tuple[NativeCheckpointShell, NativeHistoryCapture | None, NativeArchiveRows | None, NativeResetArchiveCapture | None]:
        from pal.memory.runtime_state import MemoryRuntimeStatePort

        modules: list[SnapshotModuleContribution] = []
        capture = None
        archive_rows = None
        prepared_reset = None

        async def capture_port(action: SnapshotAction, port: RuntimeStatePort) -> None:
            nonlocal capture, archive_rows, prepared_reset
            if action is not SnapshotAction.CAPTURE:
                raise RuntimeError("invalid snapshot capture action")
            if reset_archive is not None and port.module_id == "memory" and isinstance(port, MemoryRuntimeStatePort):
                payload, prepared_reset = port.snapshot_reset_archive_state(*reset_archive)
            elif prior is not None and port.module_id == "memory":
                if not isinstance(port, MemoryRuntimeStatePort):
                    raise TypeError("native checkpoint requires the typed memory runtime state port")
                if archive:
                    payload, archive_capture = port.snapshot_native_archive_state(prior)
                    capture, archive_rows = archive_capture.history, archive_capture.archive
                else:
                    payload, capture = port.snapshot_native_history(prior)
            elif archive and port.module_id == "memory" and isinstance(port, MemoryRuntimeStatePort):
                payload, archive_rows = port.snapshot_archive_state()
            else:
                payload = await _maybe_await(port.snapshot_state())
            if not isinstance(payload, Mapping):
                raise TypeError(f"runtime state for {port.module_id} is not an object")
            modules.append(SnapshotModuleContribution(port.module_id, str(port.schema_version), dict(payload)))

        ports = self._ports()
        if self.native_manifest is not None:
            await self.native_manifest.transact(SnapshotOperation.CAPTURE, ports, capture_port)
        else:
            for port in ports:
                await capture_port(SnapshotAction.CAPTURE, port)
        return NativeCheckpointShell(identity, tuple(modules)), capture, archive_rows, prepared_reset

    async def restore(
        self,
        snapshot: Mapping[str, Any],
        *,
        expected_identity: RuntimeSnapshotIdentity | None = None,
        detached_history: NativeRecoveryHistory | None = None,
    ) -> None:
        if detached_history is not None and self.native_manifest is None:
            raise ValueError("detached recovery requires the native manifest owner")
        if self.native_manifest is not None:
            value = dict(snapshot)
            self.native_manifest.validate_header(value, expected_identity=expected_identity)
            modules = dict(value["modules"])
            ports = self.native_manifest.validate_exact(self.module_registry, modules)
            prepared_native: dict[str, Any] = {}
            from pal.memory.runtime_state import MemoryRuntimeStatePort
            if detached_history is not None:
                memory_port = next((port for port in ports if port.module_id == "memory"), None)
                if not isinstance(memory_port, MemoryRuntimeStatePort) or "l1_turns" in modules["memory"]["payload"]:
                    raise ValueError("native detached history has no exact memory state port")

            async def apply(action: SnapshotAction, port: RuntimeStatePort) -> None:
                if action is SnapshotAction.PREPARE:
                    payload = dict(modules[port.module_id]["payload"])
                    if detached_history is not None and port.module_id == "memory":
                        if not isinstance(port, MemoryRuntimeStatePort):
                            raise ValueError("native detached history owner changed")
                        prepared_native[port.module_id] = port.prepare_restore_detached_history(payload, detached_history)
                    else:
                        prepared_native[port.module_id] = await _maybe_await(port.prepare_restore_state(payload))
                elif action is SnapshotAction.INSTALL:
                    await _maybe_await(port.install_prepared_state(prepared_native[port.module_id]))
                elif action is SnapshotAction.FINISH:
                    await _maybe_await(port.finish_restore_state(ports))
                else:
                    raise RuntimeError("invalid native snapshot restore action")

            await self.native_manifest.transact(SnapshotOperation.RESTORE, ports, apply)
            return
        else:
            value = validate_runtime_snapshot(snapshot, expected_identity=expected_identity)
            modules = dict(value["modules"])
            ports = self._ports()
            expected_modules = {port.module_id for port in ports}
            if set(modules) != expected_modules:
                missing = sorted(expected_modules - set(modules))
                extra = sorted(set(modules) - expected_modules)
                raise ValueError(
                    f"runtime snapshot module set mismatch: missing={missing}, extra={extra}"
                )
        prepared: list[tuple[RuntimeStatePort, Any]] = []
        for port in ports:
            record = dict(modules[port.module_id])
            payload = record.get("payload")
            readable_versions = port.readable_schema_versions
            if str(record.get("schema_version") or "") not in readable_versions:
                raise ValueError(f"runtime snapshot schema mismatch for {port.module_id}")
            if not isinstance(payload, Mapping):
                raise ValueError(f"runtime snapshot payload for {port.module_id} is invalid")
            candidate = await _maybe_await(port.prepare_restore_state(dict(payload)))
            prepared.append((port, candidate))
        # Every payload has been decoded and validated. Implementations must
        # install prepared state using non-failing pointer/state swaps only.
        for port, candidate in prepared:
            await _maybe_await(port.install_prepared_state(candidate))
        for port in ports:
            await _maybe_await(port.finish_restore_state(ports))

    async def reset(self, reason: str) -> tuple[str, ...]:
        if self.native_manifest is not None:
            async def apply(action: SnapshotAction, port: RuntimeStatePort) -> None:
                if action is not SnapshotAction.RESET:
                    raise RuntimeError("invalid native snapshot reset action")
                await _maybe_await(port.reset_state(str(reason)))

            return await self.native_manifest.transact(SnapshotOperation.RESET, self._ports(), apply)
        failures: list[str] = []
        for port in reversed(self._ports()):
            try:
                await _maybe_await(port.reset_state(str(reason)))
            except Exception as exc:
                failures.append(f"{port.module_id}: {exc}")
        if failures:
            raise RuntimeError("runtime reset failed: " + "; ".join(failures))
        return tuple(port.module_id for port in reversed(self._ports()))

    def _ports(self) -> list[RuntimeStatePort]:
        if self.native_manifest is not None:
            return self.native_manifest.ordered_ports(self.module_registry)
        ports = [
            handle.runtime_state_port
            for handle in self.module_registry.modules.values()
            if handle.runtime_state_port is not None
        ]
        module_ids = [str(port.module_id) for port in ports]
        duplicates = sorted(
            module_id
            for module_id in set(module_ids)
            if module_ids.count(module_id) > 1
        )
        if duplicates:
            raise ValueError(
                "duplicate runtime-state port module_id: "
                + ", ".join(duplicates)
            )
        return sorted(
            ports,
            key=lambda port: (int(port.state_order), str(port.module_id)),
        )


def runtime_spec_hash(
    module_registry: Any,
    *,
    identity_parts: Mapping[str, Any] | None = None,
    exclude_module_ids: frozenset[str] = frozenset(),
    schema_versions: Mapping[str, str] | None = None,
) -> str:
    """Return the deterministic restore contract for one logical coroutine.

    Restore admission may supply recorded schemas to verify an older hash.
    Callers must separately check each port's readable schema versions.
    """

    modules = sorted(
        (
            str(port.module_id),
            str((schema_versions or {}).get(port.module_id, port.schema_version)),
        )
        for handle in module_registry.modules.values()
        if (port := handle.runtime_state_port) is not None
        and port.module_id not in exclude_module_ids
    )
    payload = {
        "modules": modules,
        "identity": dict(identity_parts or {}),
    }
    return hashlib.sha256(
        json.dumps(payload, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode(
            "utf-8"
        )
    ).hexdigest()


async def _maybe_await(value: Any) -> Any:
    return await value if inspect.isawaitable(value) else value
