"""Typed Portal facade for the native FF resident journal owner."""
from __future__ import annotations

import asyncio
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Protocol, TypeVar, TYPE_CHECKING, Literal, cast

from pal.foundation.native_contracts import bind_native_factory, require_native_version
from pal.memory.persistence.contracts import NativeRecoveryWire
from pal.memory.persistence.contracts import EMPTY_HISTORY_CURSOR, HistoryCursor, NativeHistoryCapture, NativeCheckpointShell, ArchiveLaneJoin, ArchiveWriteJoin, ArchiveInventoryJoin
from pal.memory.persistence.journal_fence import HEAD_NAME
from pal.memory.persistence.journal_wire import JournalCode, MappedJournalError, WriteExtent, _pack_native, _unpack_native

if TYPE_CHECKING:
    from pal.memory.persistence.native_archive_outbox import Checkpoint, ReconcileReceipt, Receipt as OutboxReceipt

Receipt = tuple[int, int, int, int, int, int, str, bool, bytes]
AdmissionReceipt = tuple[int, int, int]
CompletionReceipt = tuple[int, int, bool, Receipt]
ArchiveValue = (tuple[Literal[0], "ReconcileReceipt"] | tuple[Literal[1], "OutboxReceipt"]
                | tuple[Literal[2], tuple["OutboxReceipt", tuple[str, ...]]])
ArchiveCompletionReceipt = tuple[int, int, bool, ArchiveValue]
_Reply = TypeVar("_Reply")
HistoryShellWire = tuple[str, str, str, int, int, str, tuple[tuple[str, str, bytes], ...]]


def _history_shell_wire(shell: NativeCheckpointShell | dict[str, Any]) -> HistoryShellWire | bytes:
    if isinstance(shell, dict):
        return _pack_native(shell)  # Explicit legacy packed-value caller.
    if not isinstance(shell, NativeCheckpointShell):
        raise TypeError("invalid native checkpoint shell")
    identity = shell.identity
    return (identity.logical_coroutine_id, identity.workflow_id, identity.stage_key, identity.sequence,
            identity.producer_fencing_token, identity.runtime_spec_hash,
            tuple((part.module_id, part.schema_version, _pack_native(part.payload)) for part in shell.modules))



class BlockingBinding(Protocol):
    def status(self) -> Receipt: ...
    def read(self) -> Receipt: ...
    def read_recovery(self) -> Receipt: ...
    def save(self, snapshot: bytes, rebase: bool) -> Receipt: ...
    def reset(self, snapshot: bytes) -> Receipt: ...
    def save_history(self, shell: HistoryShellWire | bytes, capture: object, rebase: bool) -> Receipt: ...
    def save_history_metadata(self, shell: HistoryShellWire | bytes, capture: object, metadata: object, rebase: bool) -> Receipt: ...


class AsyncBinding(Protocol):
    def status(self) -> Receipt: ...
    def wake_fd(self) -> int: ...
    def submit_read(self) -> AdmissionReceipt: ...
    def submit_read_recovery(self) -> AdmissionReceipt: ...
    def submit_save(self, snapshot: bytes, rebase: bool) -> AdmissionReceipt: ...
    def submit_history(self, shell: HistoryShellWire | bytes, capture: object, rebase: bool) -> AdmissionReceipt: ...
    def submit_history_metadata(self, shell: HistoryShellWire | bytes, capture: object, metadata: object, rebase: bool) -> AdmissionReceipt: ...
    def submit_reset(self, snapshot: bytes) -> AdmissionReceipt: ...
    def take(self, ticket: int) -> CompletionReceipt: ...
    def archive_wake_fd(self) -> int: ...
    def submit_archive(self, value: tuple[Checkpoint, bool]) -> AdmissionReceipt: ...
    def submit_archive_stage(self, command: tuple[str, bytes, int, bool]) -> AdmissionReceipt: ...
    def submit_archive_prepared(self, command: tuple[object, bool]) -> AdmissionReceipt: ...
    def submit_archive_target(self, command: tuple[str, str, int]) -> AdmissionReceipt: ...
    def submit_archive_inventory(self) -> AdmissionReceipt: ...
    def take_archive(self, ticket: int) -> ArchiveCompletionReceipt: ...
    def close_async(self) -> Receipt: ...


class NativeJournalModule(Protocol):
    PERSISTENCE_V2_ENABLED: int
    PERSISTENCE_NATIVE_MASTER_KEY_ENABLED: int
    PERSISTENCE_SNAPSHOT_AUTHORITY_ENABLED: int
    PERSISTENCE_RECOVERY_VIEW_ENABLED: int
    PERSISTENCE_TYPED_SHELL_ENABLED: int
    HISTORY_CHECKPOINT_DELTA_ENABLED: int
    HISTORY_CHECKPOINT_PIN_ENABLED: int
    PERSISTENCE_TYPED_MEMORY_METADATA_ENABLED: int
    PERSISTENCE_ASYNC_ENABLED: int
    PERSISTENCE_ARCHIVE_LANE_ENABLED: int
    def ResidentJournal(self, root: str, read_only: bool) -> BlockingBinding: ...
    def AsyncResidentJournal(self, root: str, read_only: bool) -> AsyncBinding: ...


@dataclass(frozen=True, slots=True)
class NativeJournalContract:
    module: NativeJournalModule
    history_delta: bool
    async_mode: bool
    archive_lane_enabled: bool
    require_archive_lane: bool
    blocking_factory: Callable[[str, bool], BlockingBinding] | None
    async_factory: Callable[[str, bool], AsyncBinding] | None

    @classmethod
    def bind(cls, module: object, *, history_delta: bool = False, async_mode: bool = False,
             require_archive_lane: bool = False) -> NativeJournalContract:
        native = cast(NativeJournalModule, module)
        require_native_version(lambda: native.PERSISTENCE_V2_ENABLED, 1,
                               "native persistence requires a v2 journal-enabled extension")
        require_native_version(lambda: native.PERSISTENCE_NATIVE_MASTER_KEY_ENABLED, 1,
                               "native persistence requires the native master-key owner")
        require_native_version(lambda: native.PERSISTENCE_SNAPSHOT_AUTHORITY_ENABLED, 1,
                               "native persistence requires the snapshot authority contract")
        require_native_version(lambda: native.PERSISTENCE_RECOVERY_VIEW_ENABLED, 1,
                               "native persistence requires the resident recovery view contract")
        if history_delta:
            require_native_version(lambda: native.PERSISTENCE_TYPED_SHELL_ENABLED, 1,
                                   "native persistence requires the typed snapshot shell contract")
            require_native_version(lambda: native.HISTORY_CHECKPOINT_DELTA_ENABLED, 1,
                                   "native persistence requires a history delta-enabled extension")
            require_native_version(lambda: native.HISTORY_CHECKPOINT_PIN_ENABLED, 1,
                                   "native persistence requires the checkpoint payload pin")
            require_native_version(lambda: native.PERSISTENCE_TYPED_MEMORY_METADATA_ENABLED, 2,
                                   "native persistence requires typed memory checkpoint metadata")
        blocking_factory = None
        async_factory = None
        archive_lane_enabled = False
        if async_mode:
            async_factory = bind_native_factory(
                lambda: ((native.PERSISTENCE_ASYNC_ENABLED,), native.AsyncResidentJournal),
                (1,), "native persistence requires an async-enabled extension")
            try:
                archive_lane_enabled = native.PERSISTENCE_ARCHIVE_LANE_ENABLED == 2
            except AttributeError:
                archive_lane_enabled = False
        else:
            blocking_factory = bind_native_factory(lambda: ((), native.ResidentJournal), (),
                                                  "native persistence requires the journal constructor")
        if require_archive_lane and not archive_lane_enabled:
            raise RuntimeError("native persistence requires the archive lane contract")
        return cls(native, history_delta, async_mode, archive_lane_enabled, require_archive_lane, blocking_factory, async_factory)

    def validate_async(self, owner: AsyncBinding) -> None:
        if not self.require_archive_lane:
            return
        for name, read in (
            ("status", lambda: owner.status),
            ("wake_fd", lambda: owner.wake_fd),
            ("submit_read", lambda: owner.submit_read),
            ("submit_read_recovery", lambda: owner.submit_read_recovery),
            ("submit_save", lambda: owner.submit_save),
            ("submit_reset", lambda: owner.submit_reset),
            ("take", lambda: owner.take),
            ("archive_wake_fd", lambda: owner.archive_wake_fd),
            ("submit_archive", lambda: owner.submit_archive),
            ("submit_archive_stage", lambda: owner.submit_archive_stage),
            ("submit_archive_prepared", lambda: owner.submit_archive_prepared),
            ("submit_archive_target", lambda: owner.submit_archive_target),
            ("submit_archive_inventory", lambda: owner.submit_archive_inventory),
            ("take_archive", lambda: owner.take_archive),
            ("close_async", lambda: owner.close_async),
        ):
            bind_native_factory(lambda: ((), read()), (), "native journal method unavailable: " + name)
        if self.history_delta:
            bind_native_factory(lambda: ((), owner.submit_history), (), "native journal method unavailable: submit_history")
            bind_native_factory(lambda: ((), owner.submit_history_metadata), (), "native journal method unavailable: submit_history_metadata")

    def open(self, root: Path, *, read_only: bool = False) -> NativeMappedJournalStore:
        return NativeMappedJournalStore(root, self.module, read_only=read_only,
                                        history_delta=self.history_delta, async_mode=self.async_mode, contract=self)


class NativeMappedJournalStore:
    def __init__(self, root: Path, module: object, *, read_only: bool = False, history_delta: bool = False,
                 async_mode: bool = False, contract: NativeJournalContract | None = None) -> None:
        self.root = root.resolve()
        self.read_only = read_only
        binding = contract if contract is not None else NativeJournalContract.bind(
            module, history_delta=history_delta, async_mode=async_mode)
        if binding.module is not module or binding.history_delta != history_delta or binding.async_mode != async_mode:
            raise RuntimeError("native persistence contract belongs to another composition")
        self.archive_lane_enabled = binding.archive_lane_enabled
        self._reader_active = False
        self._blocking_binding: BlockingBinding | None = None
        self._async_binding: AsyncBinding | None = None
        self._history_cursor = EMPTY_HISTORY_CURSOR
        self.sequence = self.last_bytes = 0
        self.runtime_spec_hash = ""
        if async_mode:
            assert binding.async_factory is not None
            self._async_binding = binding.async_factory(str(self.root), read_only)
            try:
                binding.validate_async(self._async_binding)
                self._receipt(self._async_binding.status())
            except BaseException as primary:
                try:
                    self.close()
                except BaseException as cleanup:
                    primary.add_note(f"native journal admission cleanup failed: {cleanup}")
                raise
        else:
            assert binding.blocking_factory is not None
            self._blocking_binding = binding.blocking_factory(str(self.root), read_only)
            self._receipt(self._blocking_binding.status())

    def _require_blocking(self) -> BlockingBinding:
        binding = self._blocking_binding
        if binding is None:
            raise MappedJournalError(JournalCode.UNAVAILABLE)
        return binding

    def _require_async(self) -> AsyncBinding:
        binding = self._async_binding
        if binding is None:
            raise MappedJournalError(JournalCode.UNAVAILABLE)
        return binding

    def close(self) -> None:
        # Resident shutdown calls this only after checkpoint tasks join.
        # Portal keeps any already-entered method receiver alive until return.
        if self._async_binding is not None:
            code, system, *_ = self._async_binding.close_async()
            if JournalCode(code) is not JournalCode.OK:
                raise MappedJournalError(JournalCode(code), system=system)
        self._async_binding = None
        self._blocking_binding = None

    def _receipt(self, value: Receipt) -> tuple[bool, bytes]:
        code, system, extent, cleanup, sequence, written, spec, changed, payload = value
        status, applied = JournalCode(code), WriteExtent(extent)
        if status is JournalCode.OK or applied is WriteExtent.COMMITTED or sequence:
            self.sequence, self.last_bytes, self.runtime_spec_hash = sequence, written, spec
        if status is not JournalCode.OK:
            raise MappedJournalError(status, extent=applied, system=system, cleanup=cleanup)
        return changed, payload

    async def _join(self, fd: int, send: Callable[[], AdmissionReceipt],
                    take: Callable[[int], tuple[int, int, bool, _Reply]]) -> tuple[_Reply, JournalCode, int, bool]:
        if self._reader_active:
            # The owner loop has one descriptor reader. The native slot
            # independently owns admission/receipt authority.
            raise MappedJournalError(JournalCode.BUSY)
        loop = asyncio.get_running_loop()
        if fd < 0:
            raise MappedJournalError(JournalCode.UNAVAILABLE)
        result: asyncio.Future[tuple[int, int, bool, _Reply]] = loop.create_future()
        ticket = 0
        registered = False
        self._reader_active = True

        def ready() -> None:
            if result.done():
                return
            try:
                completion = take(ticket)
                code, _, taken, _ = completion
                if not taken and JournalCode(code) is JournalCode.OK:
                    return  # A spurious readiness did not consume a ticket.
                loop.remove_reader(fd)
                result.set_result(completion)
            except Exception as exc:
                loop.remove_reader(fd)
                result.set_exception(exc)

        try:
            # Register the reader before native admission. A call that
            # cannot establish its receiving owner must issue no disk work.
            loop.add_reader(fd, ready)
            registered = True
            code, system, ticket = send()
            status = JournalCode(code)
            if status is not JournalCode.OK:
                raise MappedJournalError(status, system=system)
            if not ticket:
                raise RuntimeError("native journal admitted an empty ticket")
            cancelled = False
            while True:
                try:
                    transport, system, taken, receipt = await asyncio.shield(result)
                    break
                except asyncio.CancelledError:
                    # Cancellation cannot abandon an admitted disk effect.
                    # Join exact receipt even if cancelled repeatedly.
                    cancelled = True
            transport_code = JournalCode(transport)
            if not taken:
                raise MappedJournalError(transport_code, system=system)
            return receipt, transport_code, system, cancelled
        finally:
            if registered:
                loop.remove_reader(fd)
            self._reader_active = False

    async def _submit(self, send: Callable[[AsyncBinding], AdmissionReceipt]) -> tuple[bool, bytes]:
        binding = self._require_async()
        receipt, transport, system, cancelled = await self._join(
            binding.wake_fd(), lambda: send(binding), binding.take)
        value = self._receipt(receipt)
        if transport is not JournalCode.OK:
            raise MappedJournalError(transport, extent=WriteExtent(receipt[2]), system=system)
        if cancelled:
            raise asyncio.CancelledError
        return value

    async def _archive_join(self, send: Callable[[AsyncBinding], AdmissionReceipt], *, write: bool = True) -> tuple[
        ArchiveValue, JournalCode, int, bool,
    ]:
        if not self.archive_lane_enabled or (write and self.read_only):
            raise MappedJournalError(JournalCode.UNAVAILABLE)
        binding = self._require_async()
        return await self._join(binding.archive_wake_fd(), lambda: send(binding), binding.take_archive)

    async def reconcile_archive_async(self, checkpoint: Checkpoint, ranges: bool) -> ArchiveLaneJoin:
        reply, transport, system, cancelled = await self._archive_join(lambda binding: binding.submit_archive((checkpoint, ranges)))
        if reply[0] != 0:
            raise RuntimeError("native storage lane joined a foreign archive receipt type")
        return ArchiveLaneJoin(reply[1], int(transport), system, cancelled)

    async def _archive_write(self, send: Callable[[AsyncBinding], AdmissionReceipt]) -> ArchiveWriteJoin:
        reply, transport, system, cancelled = await self._archive_join(send)
        if reply[0] != 1:
            raise RuntimeError("native storage lane joined a foreign archive write receipt")
        return ArchiveWriteJoin(reply[1], int(transport), system, cancelled)

    async def stage_archive_async(self, command: tuple[str, bytes, int, bool]) -> ArchiveWriteJoin:
        return await self._archive_write(lambda binding: binding.submit_archive_stage(command))

    async def stage_archive_prepared_async(self, command: tuple[object, bool]) -> ArchiveWriteJoin:
        return await self._archive_write(lambda binding: binding.submit_archive_prepared(command))

    async def target_archive_async(self, command: tuple[str, str, int]) -> ArchiveWriteJoin:
        return await self._archive_write(lambda binding: binding.submit_archive_target(command))

    async def inventory_archive_async(self) -> ArchiveInventoryJoin:
        reply, transport, system, cancelled = await self._archive_join(lambda binding: binding.submit_archive_inventory(), write=False)
        if reply[0] != 2:
            raise RuntimeError("native storage lane joined a foreign archive inventory receipt")
        return ArchiveInventoryJoin(reply[1], int(transport), system, cancelled)

    @property
    def path(self) -> Path:
        return self.root / "data/core" / HEAD_NAME

    @property
    def history_cursor(self) -> HistoryCursor:
        return self._history_cursor

    def read(self) -> dict[str, Any] | None:
        binding = self._require_blocking()
        self._history_cursor = EMPTY_HISTORY_CURSOR
        _, payload = self._receipt(binding.read())
        return self._restore_payload(payload)

    def read_recovery(self) -> dict[str, Any] | None:
        binding = self._require_blocking()
        self._history_cursor = EMPTY_HISTORY_CURSOR
        _, payload = self._receipt(binding.read_recovery())
        return self._restore_payload(payload)

    def save(self, snapshot: dict[str, Any], *, rebase: bool = False) -> bool:
        binding = self._require_blocking()
        self._history_cursor = EMPTY_HISTORY_CURSOR
        changed, _ = self._receipt(binding.save(_pack_native(snapshot), rebase))
        return changed

    def save_history(self, shell: NativeCheckpointShell | dict[str, Any], capture: NativeHistoryCapture, *, rebase: bool = False) -> bool:
        binding = self._require_blocking()
        self._history_cursor = EMPTY_HISTORY_CURSOR
        packed = _history_shell_wire(shell)
        metadata = capture.storage_metadata()
        receipt = (binding.save_history(packed, capture.storage_payload(), rebase) if metadata is None
                   else binding.save_history_metadata(packed, capture.storage_payload(), metadata, rebase))
        changed, _ = self._receipt(receipt)
        self._history_cursor = capture.cursor
        return changed

    def reset(self, snapshot: dict[str, Any]) -> bool:
        binding = self._require_blocking()
        self._history_cursor = EMPTY_HISTORY_CURSOR
        changed, _ = self._receipt(binding.reset(_pack_native(snapshot)))
        return changed

    def _restore_payload(self, payload: bytes) -> dict[str, Any] | None:
        if not payload:
            return None
        restored = _unpack_native(payload)
        # The owner has already validated and encoded the entire snapshot.
        # This constant-time check binds the detached value to its receipt.
        if (not isinstance(restored, dict) or restored.get("sequence") != self.sequence
                or restored.get("runtime_spec_hash") != self.runtime_spec_hash):
            raise MappedJournalError(JournalCode.INVALID)
        return restored

    async def read_async(self) -> dict[str, Any] | None:
        self._history_cursor = EMPTY_HISTORY_CURSOR
        _, payload = await self._submit(lambda binding: binding.submit_read())
        return self._restore_payload(payload)

    async def read_recovery_wire_async(self) -> NativeRecoveryWire | None:
        self._history_cursor = EMPTY_HISTORY_CURSOR
        _, payload = await self._submit(lambda binding: binding.submit_read_recovery())
        if not payload:
            if self.sequence:
                raise MappedJournalError(JournalCode.INVALID)
            return None
        return NativeRecoveryWire(self.sequence, self.runtime_spec_hash, payload)

    async def read_recovery_async(self) -> dict[str, Any] | None:
        wire = await self.read_recovery_wire_async()
        return None if wire is None else self._restore_payload(wire.payload)

    async def save_async(self, snapshot: dict[str, Any], *, rebase: bool = False) -> bool:
        self._history_cursor = EMPTY_HISTORY_CURSOR
        packed = _pack_native(snapshot)
        changed, _ = await self._submit(lambda binding: binding.submit_save(packed, rebase))
        return changed

    async def save_history_async(self, shell: NativeCheckpointShell | dict[str, Any], capture: NativeHistoryCapture, *, rebase: bool = False) -> bool:
        self._history_cursor = EMPTY_HISTORY_CURSOR
        packed = _history_shell_wire(shell)
        metadata = capture.storage_metadata()
        if metadata is None:
            changed, _ = await self._submit(lambda binding: binding.submit_history(packed, capture.storage_payload(), rebase))
        else:
            changed, _ = await self._submit(lambda binding: binding.submit_history_metadata(packed, capture.storage_payload(), metadata, rebase))
        self._history_cursor = capture.cursor
        return changed

    async def reset_async(self, snapshot: dict[str, Any]) -> bool:
        self._history_cursor = EMPTY_HISTORY_CURSOR
        packed = _pack_native(snapshot)
        changed, _ = await self._submit(lambda binding: binding.submit_reset(packed))
        return changed
