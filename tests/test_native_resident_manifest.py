"""Native checkpoint manifest parity, separate from executable-state restoration."""
from __future__ import annotations

import asyncio
from copy import deepcopy
from dataclasses import dataclass, field
from types import SimpleNamespace

import pytest
import msgpack

from pal.core.native_resident_manifest import HeaderCode, NativeResidentManifest
from pal.core.runtime_state import (
    RuntimeSnapshotCoordinator,
    RuntimeSnapshotIdentity,
    runtime_spec_hash,
)
from pal.memory.persistence.checkpoint import ResidentCheckpointError
from tests.test_native_live_bridge import native_module


@dataclass
class Port:
    module_id: str
    schema_version: str
    readable_schema_versions: tuple[str, ...]
    state_order: int
    events: list = field(default_factory=list)

    def snapshot_state(self):
        return {"value": self.module_id}

    def prepare_restore_state(self, payload):
        self.events.append(("prepare", self.module_id))
        return payload

    def install_prepared_state(self, payload):
        self.events.append(("install", payload["value"]))

    def finish_restore_state(self, ports):
        self.events.append(("finish", self.module_id))


def registry(*ports):
    return SimpleNamespace(modules={
        i: SimpleNamespace(runtime_state_port=port) for i, port in enumerate(ports)
    })


HOST = "pal:resident"


@pytest.fixture
def native(native_module):
    return NativeResidentManifest(native_module, host=HOST)


def test_fingerprint_matches_legacy_bytes(native):
    ports = [
        Port("memory", "6", ("5", "6"), 30),
        Port("checklist", "1", ("1",), 10),
        Port("中文\u2028\n", 'v"\\\t', ('v"\\\t',), 10),
    ]
    for reg in (registry(), registry(*ports), registry(*reversed(ports))):
        assert native.digest(reg) == runtime_spec_hash(reg, identity_parts={"host": HOST})
        assert native.ordered_ports(reg) == RuntimeSnapshotCoordinator(reg)._ports()
    with pytest.raises(ValueError, match="duplicate runtime-state port module_id: memory"):
        native.digest(registry(ports[0], ports[0]))


def test_native_manifest_requires_owner_contract():
    for version in (1, 2, 3, 4, 5, 6):
        previous_image = SimpleNamespace(RESIDENT_MANIFEST_ENABLED=version,
                                         validate_resident_header=lambda _: 0,
                                         plan_resident_manifest=lambda _: pytest.fail("old manifest route"))
        with pytest.raises(RuntimeError, match="native resident manifest contract unavailable"):
            NativeResidentManifest(previous_image, host=HOST)


def test_native_manifest_owner_uses_exact_descriptor_values(native_module):
    owner = native_module.ResidentManifest(1)
    pure = native_module.plan_resident_manifest
    rows = (("memory", "6", ("5", "6"), 20), ("checklist", "1", ("1",), 10))
    warm = (HOST, rows, 0, "", ())
    expected = pure(warm)
    assert owner.query(warm) == expected
    assert owner.query(warm) == expected
    # Every descriptor field matters, including fields not in the digest.
    candidates = [
        ("other-host", rows, 0, "", ()),
        (HOST, tuple(reversed(rows)), 0, "", ()),
        (HOST, (("memory", "6", ("5", "6"), 0), rows[1]), 0, "", ()),
        (HOST, (("memory", "7", ("5", "7"), 20), rows[1]), 0, "", ()),
        (HOST, (("renamed", "6", ("5", "6"), 20), rows[1]), 0, "", ()),
        (HOST, (rows[0], rows[0]), 0, "", ()),
        (HOST, (("", "6", ("5", "6"), 20),), 0, "", ()),
        (HOST, rows, 0, "not a compile query", ()),
        (HOST, rows, 0, "", (("memory", "5", True, True),)),
        (HOST, (("large", "v" * 70000, ("1",), 0),), 0, "", ()),
        (HOST, (), 0, "", ()),
    ]
    for query in candidates:
        assert owner.query(query) == pure(query)
        assert owner.query(warm) == expected
    records = (("memory", "5", True, True), ("checklist", "1", True, True))
    exact = (HOST, rows, 1, "", records)
    assert owner.query(exact) == pure(exact)
    restricted = (("memory", "6", ("6",), 20), rows[1])
    refused = (HOST, restricted, 1, "", records)
    assert owner.query(refused) == pure(refused)
    assert owner.query(refused)[0] == 5  # unsupported_schema
    assert owner.query(warm) == expected
    assert native_module.ResidentManifest(999).query(warm)[0] == 1


def test_native_manifest_owner_does_not_retain_port_callbacks(native):
    a = Port("alpha", "1", ("1",), 10)
    b = Port("beta", "1", ("1",), 20)
    reg = registry(a, b)
    digest = native.digest(reg)
    assert native.ordered_ports(reg) == [a, b]
    replacement = Port("alpha", "1", ("1",), 10)
    reg.modules[0].runtime_state_port = replacement
    assert native.digest(reg) == digest
    assert native.ordered_ports(reg)[0] is replacement
    replacement.state_order = 30
    assert native.digest(reg) == digest
    assert native.ordered_ports(reg) == [b, replacement]
    replacement.schema_version = "2"
    assert native.digest(reg) == runtime_spec_hash(reg, identity_parts={"host": HOST})
    assert native.digest(reg) != digest


def test_legacy_checksum_proof_and_module_set(native):
    reg = registry(Port("memory", "6", ("5", "6"), 20),
                   Port("checklist", "1", ("1",), 10))
    records = {"memory": {"schema_version": "5", "payload": {}}}
    old_digest = runtime_spec_hash(
        reg, identity_parts={"host": HOST}, exclude_module_ids=frozenset({"checklist"}),
        schema_versions={"memory": "5"},
    )
    proof = native.upgrade(reg, records, old_digest)
    assert proof.add_checklist
    assert proof.digest == native.digest(reg)
    with pytest.raises(ResidentCheckpointError, match="runtime spec does not match"):
        native.upgrade(reg, records, "0" * 64)
    with pytest.raises(ResidentCheckpointError, match="module set"):
        native.upgrade(reg, {}, old_digest)
    with pytest.raises(ResidentCheckpointError, match="module set"):
        native.upgrade(reg, {**records, "foreign": {}}, old_digest)
    with pytest.raises(ResidentCheckpointError, match="schema is unsupported"):
        native.upgrade(reg, {"memory": {"schema_version": "4"}}, old_digest)
    with pytest.raises(ResidentCheckpointError, match="record is invalid"):
        native.upgrade(reg, {"memory": []}, old_digest)
    with pytest.raises(ValueError, match="module set mismatch"):
        native.validate_exact(reg, records)


def test_complete_manifest_is_validated_before_preparing_any_payload(native):
    events = []
    reg = registry(Port("alpha", "1", ("1",), 10, events),
                   Port("beta", "2", ("1", "2"), 20, events))
    coordinator = RuntimeSnapshotCoordinator(reg, native_manifest=native)
    identity = RuntimeSnapshotIdentity(HOST, "resident", "snapshot", 1, 1, native.digest(reg))
    snapshot = asyncio.run(coordinator.snapshot(identity))
    assert snapshot == asyncio.run(RuntimeSnapshotCoordinator(reg).snapshot(identity))
    for field_name, value, error in (
        ("schema_version", "99", "schema mismatch for beta"),
        ("payload", "not an object", "payload for beta is invalid"),
    ):
        malformed = deepcopy(snapshot)
        malformed["modules"]["beta"][field_name] = value
        with pytest.raises(ValueError, match=error):
            asyncio.run(coordinator.restore(malformed, expected_identity=identity))
        assert events == []
    malformed = deepcopy(snapshot)
    malformed["modules"]["beta"] = None
    with pytest.raises(ValueError, match="record for beta is invalid"):
        asyncio.run(coordinator.restore(malformed, expected_identity=identity))
    assert events == []
    asyncio.run(coordinator.restore(snapshot, expected_identity=identity))
    expected = list(events)
    events.clear()
    asyncio.run(RuntimeSnapshotCoordinator(reg).restore(snapshot, expected_identity=identity))
    assert events == expected == [
        ("prepare", "alpha"), ("prepare", "beta"),
        ("install", "alpha"), ("install", "beta"),
        ("finish", "alpha"), ("finish", "beta"),
    ]


def test_resident_header_validates_before_payload_callbacks(native, monkeypatch):
    events = []
    reg = registry(Port("alpha", "1", ("1",), 10, events))
    coordinator = RuntimeSnapshotCoordinator(reg, native_manifest=native)
    identity = RuntimeSnapshotIdentity(HOST, "resident", "snapshot", 0, 1, native.digest(reg))
    snapshot = asyncio.run(coordinator.snapshot(identity))

    def forbidden(*args, **kwargs):
        pytest.fail("native coordinator re-entered portable header validation")

    monkeypatch.setattr("pal.core.runtime_state.validate_runtime_snapshot", forbidden)
    for key, bad in (
        ("schema_version", 1), ("schema_version", "99"),
        ("logical_coroutine_id", "other"), ("workflow_id", "\u3000"),
        ("stage_key", ""), ("runtime_spec_hash", "\u00a0"),
        ("sequence", -1), ("sequence", True), ("sequence", "0"),
        ("producer_fencing_token", 0), ("producer_fencing_token", False),
        ("modules", []), ("unrelated", 0),
    ):
        with pytest.raises(ValueError, match="header is invalid"):
            asyncio.run(coordinator.restore({**snapshot, key: bad}, expected_identity=identity))
        assert events == []
    for key in snapshot:
        broken = dict(snapshot)
        del broken[key]
        with pytest.raises(ValueError, match="header is invalid"):
            asyncio.run(coordinator.restore(broken))
        assert events == []
    with pytest.raises(ValueError, match="identity does not match"):
        asyncio.run(coordinator.restore({**snapshot, "sequence": 1}, expected_identity=identity))
    assert events == []
    # Payload object is opaque to the header codec, even if not serializable.
    native.validate_header({**snapshot, "modules": {"opaque": object()}}, expected_identity=identity)
    asyncio.run(coordinator.restore(snapshot, expected_identity=identity))
    assert events == [("prepare", "alpha"), ("install", "alpha"), ("finish", "alpha")]


def test_native_header_wire_refuses_nonheader_data(native_module):
    command = native_module.validate_resident_header
    header = {"schema_version": "1", "logical_coroutine_id": HOST,
              "workflow_id": "resident", "stage_key": "snapshot", "sequence": 2**64 - 1,
              "producer_fencing_token": 1, "runtime_spec_hash": "test", "modules": {}}
    packed = msgpack.packb(header, use_bin_type=True)
    assert command((packed, b"")) == HeaderCode.OK
    assert command((packed, packed)) == HeaderCode.OK
    assert command((packed, b"\xc1")) == HeaderCode.INVALID
    assert command((packed[:-1], b"")) == HeaderCode.INVALID
    assert command((msgpack.packb({**header, "modules": {"unwanted": {}}}), b"")) == HeaderCode.INVALID
    duplicate = bytes([0x89]) + packed[1:] + msgpack.packb("sequence") + msgpack.packb(1)
    assert command((duplicate, b"")) == HeaderCode.INVALID


def test_native_snapshot_transaction_orders_callbacks_and_joins_failures(native):
    events = []

    class Module(Port):
        async def snapshot_state(self):
            events.append(("capture", self.module_id))
            await asyncio.sleep(0)
            return {"value": self.module_id}

        async def prepare_restore_state(self, payload):
            events.append(("prepare", self.module_id))
            await asyncio.sleep(0)
            if getattr(self, "fail", "") == "prepare":
                raise ValueError("prepare refused")
            return payload

        async def install_prepared_state(self, payload):
            events.append(("install", payload["value"]))
            if getattr(self, "fail", "") == "install":
                raise ValueError("install refused")

        async def finish_restore_state(self, ports):
            events.append(("finish", self.module_id))

        async def reset_state(self, reason):
            events.append(("reset", self.module_id, reason))
            if getattr(self, "fail", "") == "reset":
                raise ValueError("reset refused")
            if getattr(self, "fail", "") == "cancel":
                raise asyncio.CancelledError

    a, b, c = (Module(name, "1", ("1",), order) for name, order in (("a", 1), ("b", 2), ("c", 3)))
    coordinator = RuntimeSnapshotCoordinator(registry(c, a, b), native_manifest=native)
    identity = RuntimeSnapshotIdentity(HOST, HOST, "round", 1, 1, "spec")

    async def run():
        snapshot = await coordinator.snapshot(identity)
        assert events == [("capture", name) for name in "abc"]
        events.clear()
        await coordinator.restore(snapshot)
        assert events == [(phase, name) for phase in ("prepare", "install", "finish") for name in "abc"]
        events.clear()
        b.fail = "prepare"
        with pytest.raises(ValueError, match="prepare refused"):
            await coordinator.restore(snapshot)
        assert events == [("prepare", "a"), ("prepare", "b")]
        events.clear()
        b.fail = "install"
        with pytest.raises(ValueError, match="install refused"):
            await coordinator.restore(snapshot)
        assert events == [("prepare", name) for name in "abc"] + [("install", "a"), ("install", "b")]
        events.clear()
        b.fail = "reset"
        with pytest.raises(RuntimeError, match="runtime reset failed: b: reset refused"):
            await coordinator.reset("reset")
        assert events == [("reset", name, "reset") for name in "cba"]
        events.clear()
        b.fail = "cancel"
        with pytest.raises(asyncio.CancelledError):
            await coordinator.reset("cancel")
        assert events == [("reset", name, "cancel") for name in "cb"]
        events.clear()
        b.fail = ""
        assert await coordinator.reset("ok") == ("c", "b", "a")
        assert events == [("reset", name, "ok") for name in "cba"]

    asyncio.run(run())


def test_native_snapshot_transaction_receipts_refuse_wrong_or_duplicate_identity(native_module):
    transaction = native_module.ResidentSnapshotTransaction((1, ("a", "b")))
    assert transaction.next() == (0, 2, 1, 0, "a", ())
    assert transaction.acknowledge((2, 1, 0, "b", 0, "")) == (2, False)
    assert transaction.acknowledge((2, 1, 0, "a", 0, "")) == (0, False)
    assert transaction.acknowledge((2, 1, 0, "a", 0, "")) == (2, False)
    assert transaction.next() == (0, 2, 2, 1, "b", ())
    assert transaction.acknowledge((2, 2, 1, "b", 1, "refused")) == (0, False)
    assert transaction.next() == (0, 7, 0, 0, "", ("b: refused",))


def test_native_snapshot_transaction_refuses_changed_module_identity(native):
    class MutatingPort(Port):
        def prepare_restore_state(self, payload):
            self.events.append(("prepare", self.module_id))
            self.module_id = "other"
            return payload

    port = MutatingPort("memory", "1", ("1",), 1)
    coordinator = RuntimeSnapshotCoordinator(registry(port), native_manifest=native)
    identity = RuntimeSnapshotIdentity(HOST, HOST, "round", 1, 1, "spec")

    async def run():
        snapshot = await coordinator.snapshot(identity)
        with pytest.raises(RuntimeError, match="identity changed during callback"):
            await coordinator.restore(snapshot)
        assert port.events == [("prepare", "memory")]

    asyncio.run(run())


def test_native_recovery_owns_exact_and_upgrade_envelopes(native):
    from pal.memory.persistence.contracts import NativeRecoveryWire

    reg = registry(Port("memory", "6", ("5", "6"), 20),
                   Port("checklist", "1", ("1",), 10))
    digest = native.digest(reg)
    old_digest = runtime_spec_hash(reg, identity_parts={"host": HOST},
                                   exclude_module_ids=frozenset({"checklist"}),
                                   schema_versions={"memory": "5"})
    snapshot = {"schema_version": "1", "logical_coroutine_id": HOST,
                "workflow_id": "resident", "stage_key": "snapshot",
                "sequence": 2, "producer_fencing_token": 1,
                "runtime_spec_hash": old_digest,
                "modules": {"memory": {"schema_version": 5, "payload": {"opaque": ["中文", 2**63, None]}}}}
    def wire(value, *, sequence=None, stored=None):
        return NativeRecoveryWire(value["sequence"] if sequence is None else sequence,
            value["runtime_spec_hash"] if stored is None else stored,
            msgpack.packb(value, use_bin_type=True))
    upgraded = native.admit_recovery(reg, wire(snapshot))
    assert upgraded == {**snapshot, "runtime_spec_hash": digest,
                        "modules": {**snapshot["modules"], "checklist": {"schema_version": "1", "payload": {"plan": None}}}}
    # A readable historical payload is not a current-schema envelope. The
    # upgraded value must be recaptured by its owner; relabelled with today's
    # hash it is refused, exactly as the native driver asserts.
    with pytest.raises(ResidentCheckpointError, match="runtime spec does not match"):
        native.admit_recovery(reg, wire(upgraded))
    recaptured = deepcopy(upgraded)
    recaptured["modules"]["memory"]["schema_version"] = "6"
    assert native.admit_recovery(reg, wire(recaptured)) == recaptured
    assert snapshot["modules"].keys() == {"memory"}
    for wrong in (wire(snapshot, sequence=3), wire(snapshot, stored="different")):
        with pytest.raises(ResidentCheckpointError, match="identity does not match"):
            native.admit_recovery(reg, wrong)
    with pytest.raises(ResidentCheckpointError, match="invalid_header"):
        native.admit_recovery(reg, NativeRecoveryWire(2, old_digest, b"\xc1"))
    with pytest.raises(ResidentCheckpointError, match="runtime spec does not match"):
        native.admit_recovery(reg, wire({**snapshot, "runtime_spec_hash": "0" * 64}))
    invalid = deepcopy(snapshot)
    invalid["modules"]["memory"]["payload"] = "malformed"
    with pytest.raises(ValueError, match="payload for memory is invalid"):
        native.admit_recovery(reg, wire(invalid))
    foreign = deepcopy(upgraded)
    foreign["modules"]["unexpected"] = {"schema_version": "1", "payload": {}}
    with pytest.raises(ValueError, match="module set mismatch"):
        native.admit_recovery(reg, wire(foreign))
    assert all(not handle.runtime_state_port.events for handle in reg.modules.values())


def test_detached_recovery_retains_exact_explicit_original_reference_inventory(native):
    from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
    from pal.llm.serde import message_to_payload
    from pal.memory.persistence.contracts import NativeRecoveryWire
    from pal.memory.persistence.owner import snapshot_references
    from pal.shared.result_snapshot import ResultSnapshotRef
    from pal.shared.tool_protocol import ToolResultIR

    first = ResultSnapshotRef("first", "/fixture/first", "digest1", 7)
    second = ResultSnapshotRef("second", "/fixture/second", "digest2", 9)
    # Duplicate metadata identity replaces the earlier value, but preserves
    # insertion order. Keep original drafts in this read-only inventory.
    override = {**first.to_dict(), "size_bytes": "11", "coverage": "legacy"}
    draft_ref = {**second.to_dict(), "size_bytes": "12"}
    fake = ResultSnapshotRef("not-a-reference", "/fixture/fake", "digest3", 3)
    records = [{"turn_id": "saved", "state": "active", "revision": 4, "metadata": {},
                "messages": [
                    message_to_payload(LLMMessageIR(MessageRole.TOOL, (
                        ToolResultIR("call", "fixture", "old output", snapshot_refs=(first, second),
                                     structured={"unrelated": fake.to_dict()}),), message_id="r",
                        metadata={"result_snapshots": [override]})),
                    message_to_payload(LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("draft"),),
                        message_id="d", state=MessageState.IN_PROGRESS,
                        metadata={"result_snapshots": [draft_ref], "unrelated": fake.to_dict()})),
                ]}]
    reg = registry(Port("memory", "6", ("6",), 10), Port("custom", "1", ("1",), 20))
    digest = native.digest(reg)
    root = {"incarnation": "saved", "left_generation": 2,
            "cut": {"turn_count": 0, "intra_messages": 0, "revision": 1, "cut_id": "cut"},
            "abandoned_run": None}
    metadata = {"context_epoch": 7, "background_handoff_ids": ["fixture"],
                "compaction_receipts": {}, "foreign_owner_field": {"opaque": [None, 2**64 - 1]}}
    snapshot = {"schema_version": "1", "logical_coroutine_id": HOST, "workflow_id": HOST,
                "stage_key": "snapshot", "sequence": 3, "producer_fencing_token": 1,
                "runtime_spec_hash": digest,
                "modules": {"memory": {"schema_version": "6", "payload": {"l1_turns": records, "history_root": root, **metadata}},
                            "custom": {"schema_version": "1", "payload": {"opaque": [1, "中文"]}}}}
    def receipt(value):
        return NativeRecoveryWire(3, digest, msgpack.packb(value, use_bin_type=True))

    admitted = native.admit_detached_recovery(reg, receipt(snapshot))
    assert admitted.history.count == 1
    assert msgpack.unpackb(admitted.history.records, raw=False) == records
    assert admitted.history.references == snapshot_references(snapshot)
    assert [item.snapshot_id for item in admitted.history.references] == ["first", "second"]
    expected = deepcopy(snapshot)
    del expected["modules"]["memory"]["payload"]["l1_turns"]
    expected["modules"]["memory"]["payload"] = {}
    assert msgpack.unpackb(admitted.history.history_root, raw=False) == root
    assert msgpack.unpackb(admitted.history.memory_metadata, raw=False) == metadata
    assert admitted.module_snapshot == expected
    assert native.admit_recovery(reg, receipt(snapshot)) == snapshot
    assert all(not handle.runtime_state_port.events for handle in reg.modules.values())

    for invalid in (None, {}, [{"messages": [{}]}]):
        value = deepcopy(snapshot)
        value["modules"]["memory"]["payload"]["l1_turns"] = invalid
        with pytest.raises(ResidentCheckpointError, match="(invalid_history|history refused)"):
            native.admit_detached_recovery(reg, receipt(value))
    bad_ref = deepcopy(snapshot)
    bad_ref["modules"]["memory"]["payload"]["l1_turns"][0]["messages"][1]["metadata"]["result_snapshots"] = [{}]
    with pytest.raises(ResidentCheckpointError, match="invalid historical recovery reference"):
        native.admit_detached_recovery(reg, receipt(bad_ref))
    # An unrelated text or structured object never becomes a retention fact.
    assert fake not in admitted.history.references


def test_canonical_detached_references_are_typed_and_deduplicated_on_native_owner(native, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, MessageState
    from pal.llm.serde import message_to_payload
    from pal.memory.persistence.contracts import NativeRecoveryWire
    from pal.memory.persistence.owner import snapshot_references
    from pal.shared.result_snapshot import ResultSnapshotRef
    from pal.shared.tool_protocol import ToolResultIR

    first = ResultSnapshotRef("first", "/fixture/first", "digest1", 7)
    second = ResultSnapshotRef("second", "/fixture/second", "digest2", 9)
    fake = ResultSnapshotRef("not-a-reference", "/fixture/fake", "digest3", 3)
    updated = {**first.to_dict(), "size_bytes": 12, "coverage": "full"}
    defaulted = second.to_dict()
    del defaulted["origin_call_id"], defaulted["coverage"]
    rows = [{"turn_id": "saved", "state": "active", "revision": 1, "metadata": {},
             "messages": [
                 message_to_payload(LLMMessageIR(MessageRole.TOOL, (
                     ToolResultIR("call", "fixture", "old", snapshot_refs=(first, second),
                                  structured={"unrelated": fake.to_dict()}),), message_id="result")),
                 message_to_payload(LLMMessageIR(MessageRole.ASSISTANT, (), message_id="draft",
                     state=MessageState.IN_PROGRESS, metadata={"result_snapshots": [defaulted, updated]})),
             ]}]
    reg = registry(Port("memory", "6", ("6",), 100))
    digest = native.digest(reg)
    snapshot = {"schema_version": "1", "logical_coroutine_id": HOST, "workflow_id": HOST,
                "stage_key": "snapshot", "sequence": 1, "producer_fencing_token": 1,
                "runtime_spec_hash": digest, "modules": {"memory": {
                    "schema_version": "6", "payload": {"l1_turns": rows}}}}
    expected = snapshot_references(snapshot)
    assert tuple(ref.snapshot_id for ref in expected) == ("first", "second")
    assert expected[0].size_bytes == 12

    def forbidden(*args, **kwargs):
        pytest.fail("canonical recovery reference used the legacy dictionary converter")

    monkeypatch.setattr(ResultSnapshotRef, "from_dict", forbidden)
    receipt = NativeRecoveryWire(1, digest, msgpack.packb(snapshot, use_bin_type=True))
    admitted = native.admit_detached_recovery(reg, receipt)
    assert admitted.history.references == expected
    assert admitted.history.count == 1
    assert admitted.module_snapshot["modules"]["memory"]["payload"] == {}


@pytest.mark.parametrize("value", [
    None, False, True, 0, 1, -7, 0.0, -0.0, 1e20, 0.0001, 1e-6,
    "", "　identity　", [], {}, ["'quoted'", '\n', "中文", True],
    {"z": 2**64 - 1, "a": ["quote\"", None, "\t"]},
])
def test_detached_history_root_identity_coercion_preserves_legacy_display(native, value):
    from pal.memory.persistence.contracts import NativeRecoveryWire

    reg = registry(Port("memory", "6", ("6",), 100))
    digest = native.digest(reg)
    root = {"incarnation": value, "left_generation": 7,
            "cut": {"turn_count": 0, "intra_messages": 0, "revision": 3, "cut_id": value},
            "abandoned_run": {"run_id": value, "phase": "running"}}
    snapshot = {"schema_version": "1", "logical_coroutine_id": HOST, "workflow_id": HOST,
                "stage_key": "snapshot", "sequence": 1, "producer_fencing_token": 1,
                "runtime_spec_hash": digest, "modules": {"memory": {
                    "schema_version": "6", "payload": {"l1_turns": [], "history_root": root}}}}
    receipt = NativeRecoveryWire(1, digest, msgpack.packb(snapshot, use_bin_type=True))
    # The old native shell decoder sorted object keys into the durable
    # canonical order before Python's str(value or "").strip().
    expected = native.admit_recovery(reg, receipt)["modules"]["memory"]["payload"]["history_root"]
    expected["incarnation"] = str(expected["incarnation"] or "").strip()
    expected["cut"]["cut_id"] = str(expected["cut"]["cut_id"] or "").strip()
    expected["abandoned_run"]["run_id"] = str(expected["abandoned_run"]["run_id"] or "").strip()
    detached = native.admit_detached_recovery(reg, receipt)
    assert detached.module_snapshot["modules"]["memory"]["payload"] == {}
    assert msgpack.unpackb(detached.history.history_root, raw=False) == expected
    for absent in (None,):
        snapshot["modules"]["memory"]["payload"]["history_root"] = absent
        receipt = NativeRecoveryWire(1, digest, msgpack.packb(snapshot, use_bin_type=True))
        assert native.admit_detached_recovery(reg, receipt).history.history_root == b""
