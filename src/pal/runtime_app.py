from __future__ import annotations

import asyncio
import contextlib
import logging
from copy import deepcopy
import shutil
import signal
import time
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path

from pal.bootstrap import StubRuntimeHandle, compose_runtime
from pal.channel import ChannelEndpointRepository
from pal.channel.native_data import NativeChannelEndpointRepository
from pal.core.debug_dump import write_runtime_debug_dump
from pal.core.native_host import NativeCoreHost
from pal.core.native_backend import NativeDrainError
from pal.core.native_resident_manifest import NativeResidentManifest
from pal.memory.persistence.checkpoint import (
    RESIDENT_LOGICAL_COROUTINE_ID,
    ResidentCheckpointError,
)
from pal.memory.persistence.contracts import RESIDENT_HISTORY
from pal.memory.persistence.owner import ResidentHistory, ResidentHistoryPromptProvider
from pal.core.runtime_state import (
    RuntimeSnapshotCoordinator,
    runtime_spec_hash,
)
from pal.foundation.log_paths import pal_debug_log_path
from pal.wizard.runtime import DEFAULT_DB_FILENAME, DEFAULT_PAL_ENTRYPOINT, ensure_recovery_socket_channel
from pal.wizard import PalRegistration, WizardService


def _ensure_plugin_layout(runtime_root: Path, wizard: WizardService, registration: PalRegistration) -> None:
    builtin_dir = runtime_root / "plugins" / "_builtin"
    community_dir = runtime_root / "plugins" / "community"
    old_plugins = runtime_root / "plugins"

    # Upgrade: if flat plugins/ exists without _builtin/community subdirs
    if old_plugins.exists() and not builtin_dir.exists():
        community_dir.mkdir(parents=True, exist_ok=True)
        for item in list(old_plugins.iterdir()):
            if item.is_dir() and item.name not in ("_builtin", "community"):
                target = community_dir / item.name
                if not target.exists():
                    shutil.move(str(item), str(target))

    # Always sync source builtin manifests into runtime_root/plugins/_builtin.
    # This makes newly added first-party plugins appear in existing runtimes
    # without treating plugin-owned config directories as plugin bundles.
    wizard.provision_builtin_plugins(registration)


def open_runtime(runtime_root: Path, *, native_core: bool = False) -> StubRuntimeHandle:
    startup = None
    native_channel_data: NativeChannelEndpointRepository | None = None
    if native_core:
        from pal.bootstrap.native_startup import NativeStartupSelection
        startup = NativeStartupSelection.select(runtime_root)
    wizard = WizardService()
    db_path = runtime_root / DEFAULT_DB_FILENAME
    if db_path.exists():
        registration = wizard.provision_runtime(
            display_name="PalV2",
            runtime_root=runtime_root,
            db_filename=DEFAULT_DB_FILENAME,
            pal_entrypoint=DEFAULT_PAL_ENTRYPOINT,
        )
        database = wizard.create_database(registration)
        _ensure_plugin_layout(runtime_root, wizard, registration)
        if startup is not None:
            native_channel_data = startup.passive.channel_data_factory(registration.runtime.db_path)
        channel_repository = native_channel_data if native_channel_data is not None else ChannelEndpointRepository()
        had_channel_endpoints = bool(channel_repository.list_all())
        ensure_recovery_socket_channel(channel_repository, runtime_root)
        if not had_channel_endpoints:
            if native_channel_data is None:
                wizard.seed_defaults(registration)
            else:
                wizard.seed_defaults(registration, channel_repository=native_channel_data)
    elif startup is not None:
        registration = wizard.provision_runtime(
            display_name="PalV2 Stub", runtime_root=runtime_root,
            db_filename=DEFAULT_DB_FILENAME, pal_entrypoint=DEFAULT_PAL_ENTRYPOINT,
        )
        database = wizard.create_database(registration)
        native_channel_data = startup.passive.channel_data_factory(registration.runtime.db_path)
        wizard.seed_defaults(registration, channel_repository=native_channel_data)
    else:
        provisioned = wizard.provision_stub_runtime(runtime_root)
        registration = provisioned.registration
        database = provisioned.database
    return compose_runtime(
        wizard=wizard,
        registration=registration,
        database=database,
        native_core=native_core,
        _native_startup=startup,
        _native_channel_data=native_channel_data,
    )


@dataclass
class PalRuntimeApp:
    handle: StubRuntimeHandle
    loop_iterations: int = 0
    last_tick_monotonic: float = 0.0
    last_tick_utc: str = ""
    last_processed_count: int = 0
    last_debug_dump_utc: str = ""
    last_debug_dump_error: str = ""
    last_checkpoint_status: str = ""
    last_checkpoint_error: str = ""
    _checkpoint_sequence: int = field(default=0, init=False, repr=False)
    _shutdown_task: asyncio.Task[None] | None = field(default=None, init=False, repr=False)
    history: ResidentHistory = field(init=False, repr=False)
    _native_manifest: NativeResidentManifest | None = field(default=None, init=False, repr=False)

    def __post_init__(self) -> None:
        core = self.handle.core
        identity = core.context.port_registry.get("identity:identity")
        preferences = identity.get_preferences() if identity is not None else None
        journal_store = None
        native_history_store = None
        native_async_store = None
        reply_stream = None
        archive_planner = None
        archive_range_writer = None
        archive_outbox = None
        if isinstance(core, NativeCoreHost):
            bindings = self.handle.native_persistence
            if bindings is None:
                raise RuntimeError("native resident persistence was not bound at startup")
            self._native_manifest = bindings.manifest
            reply_stream = bindings.reply_stream
            archive_planner = bindings.archive_planner
            archive_range_writer = bindings.archive_range_writer
            archive_outbox = bindings.archive_outbox
            if bindings.journal is not None:
                journal_store = bindings.journal.open(self._runtime_root())
                native_async_store = journal_store
                if bindings.journal.history_delta:
                    native_history_store = journal_store
        self.history = ResidentHistory(
            self._runtime_root(), core.context, core.state.diagnostics,
            coordinator=RuntimeSnapshotCoordinator(core.context.module_registry, native_manifest=self._native_manifest),
            spec_hash=self._runtime_spec_hash,
            timezone_name=(preferences.timezone if preferences is not None else None) or "UTC",
            journal_store=journal_store,
            native_history_store=native_history_store,
            native_async_store=native_async_store,
            reply_stream=reply_stream,
            archive_planner=archive_planner,
            archive_range_writer=archive_range_writer,
            archive_outbox=archive_outbox,
        )
        core.context.port_registry.register(RESIDENT_HISTORY, self.history)
        core.context.prompt_fragment_registry.register(ResidentHistoryPromptProvider(self._runtime_root()))

    async def run(self) -> None:
        stop_event = asyncio.Event()
        loop = asyncio.get_running_loop()
        debug_signal = getattr(signal, "SIGUSR1", None)
        startup_settled = False

        def request_stop() -> None:
            stop_event.set()
            # Restore and channel startup own the runtime until they settle.
            # Do not launch a checkpoint concurrently with a restoring owner.
            if startup_settled and self._shutdown_task is None:
                self._shutdown_task = asyncio.create_task(
                    self._checkpoint_for_shutdown_async(),
                    name="pal.shutdown_checkpoint",
                )

        from pal.core.native_foreground import current_foreground
        foreground = current_foreground.get()
        if foreground is not None:
            loop.add_reader(foreground.incoming.fileno(), foreground.receive_signals, request_stop, self._schedule_debug_dump)
        else:
            for sig in (signal.SIGINT, signal.SIGTERM):
                try:
                    loop.add_signal_handler(sig, request_stop)
                except NotImplementedError:
                    pass
            if debug_signal is not None:
                try:
                    loop.add_signal_handler(debug_signal, self._schedule_debug_dump)
                except (NotImplementedError, RuntimeError, ValueError):
                    debug_signal = None
        try:
            await self._restore_checkpoint_async()
            if stop_event.is_set():
                return
            await self.handle.channel_runtime.start_async()
            if stop_event.is_set():
                return
            native = isinstance(self.handle.core, NativeCoreHost)
            if not native:
                self.handle.core.bind_async_wakeup_sources()
            publish_catalog = getattr(self.handle.core, "publish_control_catalog_async", None)
            if callable(publish_catalog):
                await publish_catalog()
            configuration_service = self.handle.configuration_service
            if configuration_service is not None:
                await configuration_service.start_async()
            if stop_event.is_set():
                return
            if native:
                # The native owner starts reducing immediately when bound;
                # hold its startup gate until every service is ready.
                self.handle.core.bind_async_wakeup_sources()
            startup_settled = True
            if isinstance(self.handle.core, NativeCoreHost):
                unsubscribe = self.handle.core.bridge.subscribe_view(self._mark_loop_tick)
                self._mark_loop_tick()
                try:
                    await stop_event.wait()
                finally:
                    unsubscribe()
            else:
                while not stop_event.is_set():
                    self._mark_loop_tick()
                    processed = await self.handle.core.run_until_idle_async(max_iterations=128)
                    self.last_processed_count = len(processed)
                    if not processed:
                        await self._wait_for_runtime_wakeup(stop_event)
        finally:
            if foreground is not None:
                loop.remove_reader(foreground.incoming.fileno())
            else:
                for sig in (signal.SIGINT, signal.SIGTERM):
                    with contextlib.suppress(RuntimeError, ValueError):
                        loop.remove_signal_handler(sig)
                if debug_signal is not None:
                    try:
                        loop.remove_signal_handler(debug_signal)
                    except (RuntimeError, ValueError):
                        pass
            if self._shutdown_task is None:
                self._shutdown_task = asyncio.create_task(
                    self._checkpoint_for_shutdown_async(),
                    name="pal.shutdown_checkpoint",
                )
            with contextlib.suppress(Exception):
                await self._shutdown_task
            try:
                await self.handle.stop_async()
            except NativeDrainError:
                self.history.store.close()
                raise
            self.history.store.close()

    async def _restore_checkpoint_async(self) -> None:
        try:
            manifest = self._native_manifest
            native_recovery = manifest is not None and self.history.native_async_store is not None
            detached_history = None
            if manifest is not None and native_recovery:
                wire = await self.history.read_native_recovery_wire_async()
                if wire is None:
                    snapshot = None
                elif self.history.native_history_store is not None:
                    admitted = manifest.admit_detached_recovery(self.handle.core.context.module_registry, wire)
                    snapshot, detached_history = admitted.module_snapshot, admitted.history
                else:
                    # Explicit portable state-port composition only; no
                    # retry from the admitted native history route.
                    snapshot = manifest.admit_recovery(self.handle.core.context.module_registry, wire)
            else:
                snapshot = await self.history.read_recovery_async()
            if snapshot is None:
                self.last_checkpoint_status = "none"
                return
            expected_spec = self._runtime_spec_hash()
            if str(snapshot.get("runtime_spec_hash") or "") != expected_spec:
                if native_recovery:
                    raise ResidentCheckpointError("native resident recovery manifest changed")
                snapshot = self._upgrade_compatible_snapshot(snapshot, expected_spec)
            if detached_history is not None:
                self.history.protect_detached_recovery(detached_history)
            else:
                self.history.protect(snapshot, restoring=True)
            await RuntimeSnapshotCoordinator(
                self.handle.core.context.module_registry, native_manifest=self._native_manifest
            ).restore(snapshot, detached_history=detached_history)
            self._checkpoint_sequence = int(snapshot.get("sequence") or 0)
            # Retain a valid recovery point during this process's lifetime.
            # Persist the normalized interruption state before releasing old
            # output leases or retiring the journal used to reconstruct it.
            saved = await self.history.checkpoint_async("restore", rebase=True)
            if not saved:
                raise ResidentCheckpointError("restored context could not be durably rebased")
            self.last_checkpoint_status = "restored"
            self.last_checkpoint_error = ""
        except Exception as exc:
            self.history.restore_failure(exc)
            self.last_checkpoint_status = "restore_failed"
            self.last_checkpoint_error = f"{type(exc).__name__}: {exc}"
            self.handle.core.state.diagnostics.append(
                {
                    "kind": "resident.checkpoint.restore_failed",
                    "error": self.last_checkpoint_error,
                }
            )

    async def _checkpoint_for_shutdown_async(self) -> None:
        core = self.handle.core
        if isinstance(core, NativeCoreHost):
            await self._checkpoint_native_shutdown_async(core)
            return
        core.state.scheduler.set_barrier("quiescing:shutdown", True)
        try:
            from pal.core.btw import cancel_btw

            await cancel_btw(core)
            await core.turn_manager.interrupt_active_turn(
                reason="process_shutdown"
            )
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(
                    core.state.resident_drained_event.wait(),
                    timeout=1.0,
                )
            # Shutdown continuity must not depend on an external model.  Save
            # the fixed L1 exactly once; the next process restores it before
            # admitting channel traffic and normal budget policy can compact
            # it later if that is actually required.
            prepare_execution = getattr(core.context.execution_runtime, "prepare_shutdown_async", None)
            if callable(prepare_execution):
                await prepare_execution()
            if core.state.resident_drained_event.is_set():
                core.context.execution_runtime.retire_tool_surface_for_shutdown()
            await self._publish_checkpoint_async()
            self.last_checkpoint_status = "l1_saved"
            self.last_checkpoint_error = ""
        except Exception as exc:
            self.last_checkpoint_status = "save_failed"
            self.last_checkpoint_error = f"{type(exc).__name__}: {exc}"
            logging.getLogger(__name__).exception("Resident checkpoint save failed; latest in-memory context was not persisted")
            core.state.diagnostics.append(
                {
                    "kind": "resident.checkpoint.save_failed",
                    "error": self.last_checkpoint_error,
                }
            )

    async def _checkpoint_native_shutdown_async(self, core: NativeCoreHost) -> None:
        core.begin_shutdown()
        try:
            await core.control_runtime.cancel_context_change(reason="process_shutdown")
            await core.wait_effects_drained()
            # Resident turns are joined before service owners quiesce. A
            # maintenance owner must finish its own work and relinquish its
            # exact native hold before the joined resident can checkpoint.
            await self.handle.quiesce_async()
            report = await core.close_async()
            if not report["clean"]:
                core.state.diagnostics.append({"kind": "native.resident.drain_incomplete", "report": report})
            await core.context.execution_runtime.prepare_shutdown_async()
            # The native resident is joined. No later request can consume its
            # frozen direct-tool manifest; terminal plugin withdrawal is legal.
            core.context.execution_runtime.retire_tool_surface_for_shutdown()
            await self._publish_checkpoint_async()
            self.last_checkpoint_status = "l1_saved"
            self.last_checkpoint_error = ""
        except Exception as exc:
            self.last_checkpoint_status = "save_failed"
            self.last_checkpoint_error = f"{type(exc).__name__}: {exc}"
            logging.getLogger(__name__).exception("Native resident checkpoint save failed")
            core.state.diagnostics.append({"kind": "resident.checkpoint.save_failed", "error": self.last_checkpoint_error})

    async def _publish_checkpoint_async(self) -> None:
        if self.history.tasks:
            await asyncio.gather(*tuple(self.history.tasks))
        if not await self.history.checkpoint_async("exit", rebase=True):
            raise ResidentCheckpointError(self.history.last_error)
        self._checkpoint_sequence = self.history.store.sequence

    def _runtime_spec_hash(self) -> str:
        if self._native_manifest is not None:
            return self._native_manifest.digest(self.handle.core.context.module_registry)
        return runtime_spec_hash(
            self.handle.core.context.module_registry,
            identity_parts={"host": RESIDENT_LOGICAL_COROUTINE_ID},
        )

    def _upgrade_compatible_snapshot(self, snapshot: dict, expected_spec: str) -> dict:
        """Admit readable schemas after proving the original restore contract.

        Payload migration remains owned by each runtime-state port. The only
        allowed module-set change is the historical empty-checklist addition.
        """
        registry = self.handle.core.context.module_registry
        if self._native_manifest is not None:
            modules = snapshot.get("modules")
            if not isinstance(modules, dict):
                raise ResidentCheckpointError("resident checkpoint modules are invalid")
            plan = self._native_manifest.upgrade(registry, modules, str(snapshot.get("runtime_spec_hash") or ""))
            if plan.digest != expected_spec:
                raise ResidentCheckpointError("resident checkpoint runtime spec does not match this runtime")
            # The native recovery view is already detached. Only the
            # admitted module envelope and digest change, never a payload.
            upgraded = {**snapshot, "modules": dict(modules), "runtime_spec_hash": expected_spec}
            if plan.add_checklist:
                upgraded["modules"]["checklist"] = {"schema_version": "1", "payload": {"plan": None}}
            return upgraded
        ports = {handle.runtime_state_port.module_id: handle.runtime_state_port
                 for handle in registry.modules.values() if handle.runtime_state_port is not None}
        modules = snapshot.get("modules")
        if not isinstance(modules, dict):
            raise ResidentCheckpointError("resident checkpoint modules are invalid")
        missing = set(ports) - set(modules)
        add_checklist = (missing == {"checklist"} and ports["checklist"].schema_version == "1")
        if set(modules) - set(ports) or (missing and not add_checklist):
            raise ResidentCheckpointError("resident checkpoint module set does not match this runtime")
        schemas = {}
        for module_id, record in modules.items():
            if not isinstance(record, dict):
                raise ResidentCheckpointError("resident checkpoint module record is invalid")
            version = str(record.get("schema_version") or "")
            if version not in ports[module_id].readable_schema_versions:
                raise ResidentCheckpointError(f"resident checkpoint schema is unsupported for {module_id}")
            schemas[module_id] = version
        legacy_hash = runtime_spec_hash(
            registry, identity_parts={"host": RESIDENT_LOGICAL_COROUTINE_ID},
            exclude_module_ids=frozenset(missing), schema_versions=schemas,
        )
        if snapshot.get("runtime_spec_hash") != legacy_hash:
            raise ResidentCheckpointError("resident checkpoint runtime spec does not match this runtime")
        upgraded = deepcopy(snapshot)
        if add_checklist:
            upgraded["modules"]["checklist"] = {"schema_version": "1", "payload": {"plan": None}}
        upgraded["runtime_spec_hash"] = expected_spec
        return upgraded

    async def _wait_for_runtime_wakeup(self, stop_event: asyncio.Event) -> None:
        timeout = self.handle.core.next_wakeup_timeout_seconds()
        wake_task = asyncio.create_task(self.handle.core.wait_for_ready_async(timeout=timeout))
        stop_task = asyncio.create_task(stop_event.wait())
        try:
            done, pending = await asyncio.wait({wake_task, stop_task}, return_when=asyncio.FIRST_COMPLETED)
            _ = done
            for task in pending:
                task.cancel()
        finally:
            for task in (wake_task, stop_task):
                with contextlib.suppress(asyncio.CancelledError):
                    await task

    def _mark_loop_tick(self) -> None:
        self.loop_iterations += 1
        self.last_tick_monotonic = time.monotonic()
        self.last_tick_utc = datetime.now(timezone.utc).isoformat()

    def _schedule_debug_dump(self) -> None:
        task = asyncio.create_task(self._write_debug_dump_async(), name="pal.debug_dump")
        task.add_done_callback(self._record_debug_dump_failure)

    async def _write_debug_dump_async(self) -> None:
        write_runtime_debug_dump(
            self.handle,
            app_snapshot=self._debug_snapshot(),
            path=pal_debug_log_path(self._runtime_root()),
        )
        self.last_debug_dump_utc = datetime.now(timezone.utc).isoformat()
        self.last_debug_dump_error = ""

    def _record_debug_dump_failure(self, task: asyncio.Task[None]) -> None:
        try:
            task.result()
        except Exception as exc:
            self.last_debug_dump_error = f"{type(exc).__name__}: {exc}"

    def _debug_snapshot(self) -> dict[str, object]:
        execution = self.handle.core.context.execution_runtime.execution_diagnostics()
        return {
            "execution": execution,
            "loop_iterations": self.loop_iterations,
            "last_tick_monotonic": self.last_tick_monotonic,
            "last_tick_utc": self.last_tick_utc,
            "last_processed_count": self.last_processed_count,
            "last_debug_dump_utc": self.last_debug_dump_utc,
            "last_debug_dump_error": self.last_debug_dump_error,
            "last_checkpoint_status": self.last_checkpoint_status,
            "last_checkpoint_error": self.last_checkpoint_error,
            "resident_history": self.history.inspect(),
        }

    def _runtime_root(self) -> Path:
        return Path(self.handle.registration.runtime.runtime_root)


def build_runtime_app(runtime_root: Path, *, native_core: bool = False) -> PalRuntimeApp:
    return PalRuntimeApp(handle=open_runtime(runtime_root, native_core=native_core))
