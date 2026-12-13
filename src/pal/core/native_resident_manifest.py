"""Native read-only checkpoint schema and fingerprint contract."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from typing import Any, Awaitable, Callable, Mapping, Protocol, TYPE_CHECKING, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.memory.persistence.checkpoint import ResidentCheckpointError
from pal.memory.persistence.contracts import NativeAdmittedRecovery, NativeRecoveryHistory, NativeRecoveryWire, RuntimeSnapshotIdentity, RUNTIME_SNAPSHOT_SCHEMA_VERSION
from pal.memory.persistence.journal_wire import _pack_native, _unpack_native
from pal.shared.result_snapshot import ResultSnapshotRef
import json

if TYPE_CHECKING:
    from pal.core.runtime_state import RuntimeStatePort


class ManifestMode(IntEnum):
    COMPILE = 0
    EXACT = 1
    UPGRADE = 2


class ManifestCode(IntEnum):
    OK = 0
    INVALID_DESCRIPTOR = 1
    DUPLICATE_MODULE = 2
    MODULE_SET = 3
    INVALID_RECORD = 4
    UNSUPPORTED_SCHEMA = 5
    INVALID_PAYLOAD = 6
    HASH_UNAVAILABLE = 7
    HASH_MISMATCH = 8


class RecoveryCode(IntEnum):
    OK = 0
    INVALID_HEADER = 1
    IDENTITY_MISMATCH = 2
    INVALID_MANIFEST = 3
    ENCODE_FAILURE = 4
    INVALID_HISTORY = 5


class HeaderCode(IntEnum):
    OK = 0
    INVALID = 1
    IDENTITY_MISMATCH = 2


class SnapshotOperation(IntEnum):
    CAPTURE = 0
    RESTORE = 1
    RESET = 2


class SnapshotAction(IntEnum):
    CAPTURE = 1
    PREPARE = 2
    INSTALL = 3
    FINISH = 4
    RESET = 5
    DONE = 6
    FAILED = 7


SnapshotStep = tuple[int, int, int, int, str, tuple[str, ...]]
SnapshotReceipt = tuple[int, int, int, str, int, str]


class SnapshotTransactionBinding(Protocol):
    def next(self) -> SnapshotStep: ...
    def acknowledge(self, receipt: SnapshotReceipt) -> tuple[int, bool]: ...


ModuleValue = tuple[str, str, tuple[str, ...], int]
StoredValue = tuple[str, str, bool, bool]
ManifestQuery = tuple[str, tuple[ModuleValue, ...], int, str, tuple[StoredValue, ...]]
ManifestReceipt = tuple[int, str, str, bool, tuple[str, ...], str, tuple[str, ...], tuple[str, ...], tuple[str, ...]]


class ManifestBinding(Protocol):
    def query(self, value: ManifestQuery) -> ManifestReceipt: ...
    def admit_recovery(self, value: tuple[ManifestQuery, int, str, bytes, bool]) -> tuple[int, ManifestReceipt, bool, bytes, bytes, int, bytes, bytes]: ...


class ManifestModule(Protocol):
    RESIDENT_MANIFEST_ENABLED: int
    RESIDENT_SNAPSHOT_TRANSACTION_ENABLED: int
    def ResidentSnapshotTransaction(self, query: tuple[int, tuple[str, ...]]) -> SnapshotTransactionBinding: ...
    def ResidentManifest(self, version: int) -> ManifestBinding: ...
    def validate_resident_header(self, value: tuple[bytes, bytes]) -> int: ...
    def read_cold_recovery_references(self, value: bytes) -> tuple[
        int, str, int, tuple[str, ...], tuple[tuple[str, str, str, int, str, str], ...], str | None]: ...


@dataclass(frozen=True)
class ManifestPlan:
    digest: str
    add_checklist: bool
    order: tuple[str, ...]


class NativeResidentManifest:
    """Only immutable module/schema facts cross this Portal contract."""

    def __init__(self, module: object, *, host: str, require_detached_recovery: bool = False) -> None:
        native = cast(ManifestModule, module)
        failure = "native resident manifest contract unavailable"
        factory = bind_native_factory(lambda: ((native.RESIDENT_MANIFEST_ENABLED,), native.ResidentManifest),
                                      (7,), failure)
        self._validate_header = bind_native_factory(lambda: ((), native.validate_resident_header), (), failure)
        self._transaction_factory = bind_native_factory(
            lambda: ((native.RESIDENT_SNAPSHOT_TRANSACTION_ENABLED,), native.ResidentSnapshotTransaction),
            (1,), "native resident snapshot transaction contract unavailable")
        try:
            reader = native.read_cold_recovery_references
        except AttributeError:
            reader = None
        self._read_references = reader if callable(reader) else None
        if require_detached_recovery and self._read_references is None:
            raise RuntimeError("native recovery reference contract unavailable")
        self._owner = factory(1)
        self._host = host

    def validate_header(self, snapshot: Mapping[str, Any], *,
                        expected_identity: RuntimeSnapshotIdentity | None = None) -> None:
        # Erase payload contents, not field names. Invalid containers remain
        # invalid shape markers; the native journal's header contract alone
        # interprets the fields. No traversal of module payloads is needed.
        header: dict[str, Any] = {key: ({} if isinstance(value, Mapping) else None) if key == "modules"
                  else value if type(value) in (str, int, bool) else None
                  for key, value in snapshot.items()}
        expected = (b"" if expected_identity is None else _pack_native({
            "schema_version": RUNTIME_SNAPSHOT_SCHEMA_VERSION,
            **expected_identity.to_dict(), "modules": {},
        }))
        code = HeaderCode(self._validate_header((_pack_native(header), expected)))
        if code is HeaderCode.IDENTITY_MISMATCH:
            raise ValueError("runtime snapshot identity does not match the requested incarnation")
        if code is not HeaderCode.OK:
            raise ValueError("runtime snapshot header is invalid")

    @staticmethod
    def _ports(registry: Any) -> list[RuntimeStatePort]:
        return [handle.runtime_state_port for handle in registry.modules.values()
                if handle.runtime_state_port is not None]

    @staticmethod
    def _descriptors(ports: list[RuntimeStatePort]) -> tuple[ModuleValue, ...]:
        return tuple((str(port.module_id), str(port.schema_version),
                      tuple(port.readable_schema_versions), int(port.state_order)) for port in ports)

    def admit_recovery(self, registry: Any, wire: NativeRecoveryWire) -> dict[str, Any]:
        # Explicit whole-value converter for portable state ports.
        snapshot, _, _, _, _ = self._admit_recovery(registry, wire, detach_history=False)
        return snapshot

    def admit_detached_recovery(self, registry: Any, wire: NativeRecoveryWire) -> NativeAdmittedRecovery:
        reader = self._read_references
        if reader is None:
            raise ResidentCheckpointError("native recovery reference contract unavailable")
        snapshot, records, count, metadata, root = self._admit_recovery(registry, wire, detach_history=True)
        code, diagnostic, observed, shapes, canonical, legacy = reader(records)
        if code != 0:
            raise ResidentCheckpointError(f"native recovery history refused: {diagnostic}")
        if (type(observed) is not int or observed != count or not isinstance(shapes, tuple)
                or not isinstance(canonical, tuple) or (legacy is not None and
                    (not isinstance(legacy, str) or bool(canonical)))):
            raise ResidentCheckpointError("invalid native recovery reference receipt")
        # Preserve the existing replay-identity and exact reference checks.
        # Only explicit noncanonical cold records need the legacy value
        # converter; canonical rows already have stable native dedup order.
        from pal.llm.ir import WireShape
        try:
            for shape in shapes:
                WireShape(shape)
            if legacy is None:
                references = tuple(ResultSnapshotRef(*row) for row in canonical)
                if len({ref.snapshot_id for ref in references}) != len(references):
                    raise ResidentCheckpointError("invalid native recovery reference identity receipt")
            else:
                items = json.loads(legacy)
                if not isinstance(items, list):
                    raise ResidentCheckpointError("invalid native recovery reference receipt")
                refs: dict[str, ResultSnapshotRef] = {}
                for item in items:
                    reference = ResultSnapshotRef.from_dict(item)
                    refs[reference.snapshot_id] = reference
                references = tuple(refs.values())
        except ResidentCheckpointError:
            raise
        except (AttributeError, KeyError, TypeError, ValueError, OverflowError) as error:
            raise ResidentCheckpointError("invalid historical recovery reference or replay identity") from error
        return NativeAdmittedRecovery(snapshot, NativeRecoveryHistory(records, count, references, metadata, root))

    def _admit_recovery(self, registry: Any, wire: NativeRecoveryWire, *,
                        detach_history: bool) -> tuple[dict[str, Any], bytes, int, bytes, bytes]:
        ports = self._ports(registry)
        query: ManifestQuery = (self._host, self._descriptors(ports), int(ManifestMode.COMPILE), "", ())
        code, result, upgraded, payload, records, count, metadata, root = self._owner.admit_recovery(
            (query, wire.sequence, wire.runtime_spec_hash, wire.payload, detach_history))
        status = RecoveryCode(code)
        raw, digest, _, _, order, module, missing, extra, duplicates = result
        if status is RecoveryCode.INVALID_MANIFEST:
            self._refused(ManifestCode(raw), ManifestMode.UPGRADE if upgraded else ManifestMode.EXACT,
                          module, missing, extra, duplicates)
        if status is RecoveryCode.IDENTITY_MISMATCH:
            raise ResidentCheckpointError("resident checkpoint identity does not match its journal receipt")
        if status is not RecoveryCode.OK:
            raise ResidentCheckpointError(f"native resident recovery {status.name.lower()}")
        if raw != ManifestCode.OK or len(digest) != 64 or len(order) != len(ports) or not payload:
            raise ResidentCheckpointError("native resident recovery returned an invalid receipt")
        snapshot = _unpack_native(payload)
        if (not isinstance(snapshot, dict) or snapshot.get("sequence") != wire.sequence
                or snapshot.get("runtime_spec_hash") != digest):
            raise ResidentCheckpointError("native resident recovery returned a foreign snapshot")
        if detach_history:
            memory = snapshot.get("modules", {}).get("memory", {}).get("payload", {})
            if (not records or type(count) is not int or count < 0 or not isinstance(memory, dict)
                    or memory or not isinstance(metadata, bytes) or not metadata or not isinstance(root, bytes)):
                raise ResidentCheckpointError("invalid detached memory recovery receipt")
        elif records or count or metadata or root:
            raise ResidentCheckpointError("unexpected detached history receipt")
        return snapshot, records, count, metadata, root

    def _plan(self, ports: list[RuntimeStatePort], mode: ManifestMode,
              modules: Mapping[str, Any] | None = None, digest: str = "") -> ManifestPlan:
        descriptors = self._descriptors(ports)
        stored: list[StoredValue] = []
        if modules is not None:
            for key, record in modules.items():
                if not isinstance(key, str):
                    raise ValueError("runtime snapshot module identity is invalid")
                valid = isinstance(record, dict if mode is ManifestMode.UPGRADE else Mapping)
                version = str(record.get("schema_version") or "") if valid else ""
                payload = valid and isinstance(record.get("payload"), Mapping)
                stored.append((key, version, valid, payload))
        code, expected, _, add_checklist, order, module, missing, extra, duplicates = self._owner.query(
            (self._host, descriptors, int(mode), digest, tuple(stored)))
        status = ManifestCode(code)
        if status is not ManifestCode.OK:
            self._refused(status, mode, module, missing, extra, duplicates)
        if len(expected) != 64 or len(order) != len(ports):
            raise ValueError("native resident manifest returned an invalid receipt")
        return ManifestPlan(expected, add_checklist, order)

    @staticmethod
    def _refused(code: ManifestCode, mode: ManifestMode, module: str,
                 missing: tuple[str, ...], extra: tuple[str, ...], duplicates: tuple[str, ...]) -> None:
        if code is ManifestCode.DUPLICATE_MODULE:
            raise ValueError("duplicate runtime-state port module_id: " + ", ".join(duplicates))
        if code is ManifestCode.HASH_MISMATCH:
            # The same fact in both modes: the recorded schema versions do not
            # authenticate against the stored spec hash. A readable legacy
            # payload relabelled with today's hash is refused, not upgraded.
            raise ResidentCheckpointError("resident checkpoint runtime spec does not match this runtime")
        if mode is ManifestMode.UPGRADE:
            if code is ManifestCode.MODULE_SET:
                raise ResidentCheckpointError("resident checkpoint module set does not match this runtime")
            if code is ManifestCode.INVALID_RECORD:
                raise ResidentCheckpointError("resident checkpoint module record is invalid")
            if code is ManifestCode.UNSUPPORTED_SCHEMA:
                raise ResidentCheckpointError(f"resident checkpoint schema is unsupported for {module}")
            raise ResidentCheckpointError(f"native resident manifest {code.name.lower()}")
        if code is ManifestCode.MODULE_SET:
            raise ValueError(f"runtime snapshot module set mismatch: missing={list(missing)}, extra={list(extra)}")
        if code is ManifestCode.UNSUPPORTED_SCHEMA:
            raise ValueError(f"runtime snapshot schema mismatch for {module}")
        if code is ManifestCode.INVALID_PAYLOAD:
            raise ValueError(f"runtime snapshot payload for {module} is invalid")
        if code is ManifestCode.INVALID_RECORD:
            raise ValueError(f"runtime snapshot module record for {module} is invalid")
        raise ValueError(f"native resident manifest {code.name.lower()}")

    def digest(self, registry: Any) -> str:
        return self._plan(self._ports(registry), ManifestMode.COMPILE).digest

    @staticmethod
    def _ordered(ports: list[RuntimeStatePort], plan: ManifestPlan) -> list[RuntimeStatePort]:
        by_id = {str(port.module_id): port for port in ports}
        return [by_id[module] for module in plan.order]

    def ordered_ports(self, registry: Any) -> list[RuntimeStatePort]:
        ports = self._ports(registry)
        return self._ordered(ports, self._plan(ports, ManifestMode.COMPILE))

    def validate_exact(self, registry: Any, modules: Mapping[str, Any]) -> list[RuntimeStatePort]:
        ports = self._ports(registry)
        return self._ordered(ports, self._plan(ports, ManifestMode.EXACT, modules))

    def upgrade(self, registry: Any, modules: Mapping[str, Any], stored_digest: str) -> ManifestPlan:
        return self._plan(self._ports(registry), ManifestMode.UPGRADE, modules, stored_digest)

    async def transact(self, operation: SnapshotOperation, ports: list[RuntimeStatePort],
                       callback: Callable[[SnapshotAction, RuntimeStatePort], Awaitable[None]]) -> tuple[str, ...]:
        identities = tuple(str(port.module_id) for port in ports)
        transaction = self._transaction_factory((int(operation), identities))
        visited: list[str] = []
        while True:
            code, raw_action, ticket, index, module, failures = transaction.next()
            if code != 0:
                raise RuntimeError(f"native snapshot transaction refused ({code})")
            action = SnapshotAction(raw_action)
            if action is SnapshotAction.DONE:
                return tuple(visited)
            if action is SnapshotAction.FAILED:
                prefix = "runtime reset failed: " if operation is SnapshotOperation.RESET else "native snapshot transaction failed: "
                raise RuntimeError(prefix + "; ".join(failures))
            if not ticket or not 0 <= index < len(ports) or module != identities[index]:
                raise RuntimeError("native snapshot transaction returned an invalid callback receipt")
            try:
                port = ports[index]
                if str(port.module_id) != module:
                    raise RuntimeError("snapshot module identity changed before callback")
                await callback(action, port)
                if str(port.module_id) != module:
                    raise RuntimeError("snapshot module identity changed during callback")
            except BaseException as exc:
                # A normal failed reset callback may be joined and the owner
                # can request the next independent reset. Cancellation never
                # starts another callback. Other phases fail closed.
                code, continue_after_failure = transaction.acknowledge(
                    (int(action), ticket, index, module, 1 if isinstance(exc, Exception) else 2, str(exc)))
                if code != 0:
                    raise RuntimeError(f"native snapshot failure receipt refused ({code})") from exc
                if not continue_after_failure:
                    raise
            else:
                code, continue_after_failure = transaction.acknowledge((int(action), ticket, index, module, 0, ""))
                if code != 0 or continue_after_failure:
                    raise RuntimeError(f"native snapshot callback receipt refused ({code})")
            visited.append(module)
