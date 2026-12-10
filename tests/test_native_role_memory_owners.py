"""Selected role Memory data composition, without a role process or execution effects."""
from __future__ import annotations

from copy import deepcopy
from types import SimpleNamespace

import pytest

from pal.bunshin.runner_components.memory_runtime import NativeRoleMemoryOwners, build_role_memory
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.memory import MemoryService
from pal.memory.metadata_state import NativeMemoryMetadataState
from pal.memory.native_recall import NativeRecallPolicy
from pal.memory.native_providers import NativeL3PluginRegistry
from pal.memory.native_turn_storage import NativeTurnTable
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.role_recall_ledger import NativeRoleRecallLedger, PortableRoleRecallLedger
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


def role_state(service):
    service.begin_l1_turn("fixture-turn", user_message=LLMMessageIR(
        MessageRole.USER, (TextPartIR("private fixture question"),), message_id="fixture-user",
    ))
    service.upsert_l1_assistant("fixture-turn", LLMMessageIR(
        MessageRole.ASSISTANT, (TextPartIR("private fixture reply"),), message_id="fixture-reply",
    ))
    service.settle_l1_turn("fixture-turn")
    service.context_epoch = 4
    service.background_handoff_ids.add("fixture-background")
    if service.role_recall_refs is not None:
        service.role_recall_refs["fixture-entry"] = "fact:fixture"


@pytest.mark.parametrize("pinned", [False, True])
def test_selected_role_history_and_metadata_owned_natively_across_checkpoint(native_module, monkeypatch, pinned):
    portable = MemoryService(l2_store=None, role_recall_refs={} if pinned else None)
    role_state(portable)
    legacy_port = MemoryRuntimeStatePort(portable)
    legacy = legacy_port.snapshot_state()
    selected = NativeRoleMemoryOwners.bind(native_module, pinned=pinned)
    service = selected.service
    assert isinstance(service.l1_store.turns._records, NativeTurnTable)
    assert isinstance(service.metadata_state, NativeMemoryMetadataState)
    assert isinstance(service.recall_policy, NativeRecallPolicy)
    assert isinstance(service.providers, NativeL3PluginRegistry)
    assert service.providers.owns_selector(service.l3_selector)
    assert service.history_owner_factory is not None
    assert service.l2_store is None and (service.role_recall_refs is not None) == pinned
    assert (selected.binding is not None) == pinned
    if pinned:
        assert isinstance(service.role_recall_ledger, NativeRoleRecallLedger)
    assert not selected.checkpoint_metadata.retires_legacy_projection
    port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=selected.checkpoint_metadata)

    from pal.memory import runtime_state
    def forbidden(*args, **kwargs):
        pytest.fail("selected role checkpoint entered portable history reconstruction")

    with monkeypatch.context() as patch:
        patch.setattr(runtime_state, "_prepared_history_root", forbidden)
        patch.setattr(runtime_state, "_portable_checkpoint_metadata", forbidden)
        port.install_prepared_state(port.prepare_restore_state(deepcopy(legacy)))

    assert service.l1_store.turns.capture_complete_native_history() is not None
    seen = port.snapshot_state()
    assert seen["l1_turns"] == legacy["l1_turns"]
    assert seen["context_epoch"] == legacy["context_epoch"]
    assert seen["background_handoff_ids"] == legacy["background_handoff_ids"]
    assert seen.get("role_recall_refs") == legacy.get("role_recall_refs")
    if pinned:
        ledger = service.role_recall_ledger
        assert isinstance(ledger, NativeRoleRecallLedger)
        with pytest.raises(ValueError, match="role recall references"):
            port.prepare_restore_state({**seen, "role_recall_refs": {"bad": "invalid"}})
        assert service.role_recall_ledger is ledger
        assert ledger.snapshot() == legacy["role_recall_refs"]
    assert "l2_entries" not in seen
    assert service.history_root.owner_state()["incarnation"] == seen["history_root"]["incarnation"]

    # Continue the same Native data owner after cold restore, not a second
    # Python history table. A legacy reader still sees the existing schema.
    service.begin_l1_turn("successor", user_message=LLMMessageIR(
        MessageRole.USER, (TextPartIR("one more fixture"),), message_id="successor-user",
    ))
    service.settle_l1_turn("successor")
    successor = port.snapshot_state()
    restored = NativeRoleMemoryOwners.bind(native_module, pinned=pinned)
    restored_port = MemoryRuntimeStatePort(restored.service, native_checkpoint_metadata=restored.checkpoint_metadata)
    restored_port.install_prepared_state(restored_port.prepare_restore_state(deepcopy(successor)))
    assert restored_port.snapshot_state()["l1_turns"] == successor["l1_turns"]
    assert restored_port.snapshot_state().get("role_recall_refs") == successor.get("role_recall_refs")
    legacy_port.install_prepared_state(legacy_port.prepare_restore_state(deepcopy(successor)))
    assert legacy_port.snapshot_state()["l1_turns"] == successor["l1_turns"]
    assert legacy_port.snapshot_state().get("role_recall_refs") == successor.get("role_recall_refs")


@pytest.mark.parametrize("retained", [False, True])
def test_selected_role_uses_native_recall_projection_on_exact_existing_read_only_provider(native_module, tmp_path, monkeypatch, retained):
    from pal.memory.capabilities import MemoryIntrospectionProvider
    from pal.memory.contracts import L3CommitRequest
    from pal.memory.embedding import HashingEmbedder
    from pal.memory.recall import PortableRecallPolicy
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
    from pal.shared import IntrospectionCall

    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    writer = SQLiteVecL3Plugin(MemoryService(), repository=storage.open(), embedding_provider=HashingEmbedder(dimension=24))
    try:
        ref = writer.commit(L3CommitRequest(kind="fact", summary="private fixture memory",
                                            search_text="private fixture memory")).document_id
        storage.pin("workflow")
    finally:
        writer.close()
    if retained:
        from tests.test_native_generation_retention import _generation, _publish_head
        _generation(storage, "next")
        _publish_head(storage, "next")
    owners = NativeRoleMemoryOwners.bind(native_module, pinned=True)
    assert owners.binding is not None
    role = build_role_memory(tmp_path, service=owners.service, workflow_id="workflow", native_binding=owners.binding)
    try:
        owners.service.register_l3_provider(role.provider)
        assert role.provider.repository.generation_id == "initial"
        assert owners.service.providers.owns_selector(owners.service.l3_selector)
        observed = []
        physical = role.provider.recall

        def once(query):
            result = physical(query)
            observed.append(result)
            return result

        monkeypatch.setattr(role.provider, "recall", once)
        args = {"mem_ref": ref, "view": "origin"}
        with monkeypatch.context() as patch:
            patch.setattr(PortableRecallPolicy, "recall", lambda *a, **kw: pytest.fail("selected role used legacy recall policy"))
            patch.setattr(PortableRoleRecallLedger, "record", lambda *a, **kw: pytest.fail("selected role used portable reference ledger"))
            native = MemoryIntrospectionProvider(owners.service, None).recall(IntrospectionCall("recall_memory", args))
        assert len(observed) == 1
        portable = PortableRecallPolicy().recall(args, role.provider.provider_id,
            lambda _: SimpleNamespace(recall=lambda query: observed[0]))
        assert native == portable
        assert observed[0].metadata["lookup_status"] == "found"
        assert owners.service.role_recall_refs and ref in owners.service.role_recall_refs.values()
        port = MemoryRuntimeStatePort(owners.service, native_checkpoint_metadata=owners.checkpoint_metadata)
        assert ref in port.snapshot_state()["role_recall_refs"].values()
        assert isinstance(owners.service.role_recall_ledger, NativeRoleRecallLedger)
        with monkeypatch.context() as patch:
            patch.setattr(PortableRoleRecallLedger, "sources", lambda *a, **kw: pytest.fail("portable sources"))
            patch.setattr(PortableRoleRecallLedger, "remove_refs", lambda *a, **kw: pytest.fail("portable removal"))
            assert owners.service.result_memory_refs() == [ref]
            owners.service.remove_projected_entries([ref])
            assert owners.service.result_memory_refs() == []
    finally:
        role.close()


def test_selected_role_without_l3_still_requires_native_history_contract_before_database(tmp_path, monkeypatch):
    from pal.bunshin.ipc import BUNSHIN_NATIVE_MODEL_RPC_ENV
    from pal.bunshin.runner_components import runtime_build

    monkeypatch.setenv(BUNSHIN_NATIVE_MODEL_RPC_ENV, "1")
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: SimpleNamespace())
    monkeypatch.setattr(runtime_build, "PalV2Database", lambda *args, **kwargs: pytest.fail("cold failure entered runtime construction"))
    with pytest.raises(RuntimeError, match="native conversation stamp owner contract unavailable"):
        runtime_build.build_slim_bunshin_runtime(tmp_path, llm_authority="manager_proxy", run_id="private-role-fixture")
    assert not list(tmp_path.iterdir())


def test_selected_role_proposal_data_uses_native_normalizer(native_module, monkeypatch):
    from pal.memory.proposals import normalize_memory_candidates

    payload = [
        {"kind": "fact", "title": "private fixture", "summary": "A local memory note",
         "source_excerpt": "fixture text", "topics": ["fixture"]},
        {"kind": "unknown", "summary": "invalid fixture"},
    ]
    expected = normalize_memory_candidates(payload, limit=4)
    owners = NativeRoleMemoryOwners.bind(native_module, pinned=True)
    monkeypatch.setattr("pal.memory.proposals.normalize_memory_candidates", lambda *a, **kw: pytest.fail("portable candidate normalizer used"))
    assert owners.service.memory_candidate_normalizer(payload, limit=4) == expected


@pytest.mark.parametrize("native_seal", [False, True])
def test_selected_role_native_memory_snapshot_roundtrips_existing_v8_envelope(native_module, tmp_path, native_seal):
    from pal.bunshin.checkpoint import seal_agent_session_checkpoint
    from pal.bunshin.native_checkpoint import NativeRoleCheckpointOpener
    from tests.test_bunshin_checkpoint import _private_checkpoint

    owners = NativeRoleMemoryOwners.bind(native_module, pinned=True)
    role_state(owners.service)
    port = MemoryRuntimeStatePort(owners.service, native_checkpoint_metadata=owners.checkpoint_metadata)
    payload = port.snapshot_state()
    private = _private_checkpoint()
    private["runtime_snapshot"]["modules"]["memory"] = {"schema_version": port.schema_version, "payload": payload}
    codec = NativeRoleCheckpointOpener(native_module)
    if native_seal:
        from pal.foundation.encryption import ensure_runtime_snapshot_key
        ensure_runtime_snapshot_key(tmp_path)
        envelope = codec.seal(tmp_path, private)
    else:
        envelope = seal_agent_session_checkpoint(tmp_path, private)
    opened = codec.open(tmp_path, envelope, read_only=True)
    memory_payload = opened["runtime_snapshot"]["modules"]["memory"]["payload"]
    restored = NativeRoleMemoryOwners.bind(native_module, pinned=True)
    restored_port = MemoryRuntimeStatePort(restored.service, native_checkpoint_metadata=restored.checkpoint_metadata)
    restored_port.install_prepared_state(restored_port.prepare_restore_state(memory_payload))
    assert restored_port.snapshot_state()["l1_turns"] == payload["l1_turns"]
    assert restored_port.snapshot_state()["role_recall_refs"] == payload["role_recall_refs"]


def test_selected_role_migrates_legacy_projected_references_to_native_ledger(native_module):
    from pal.memory.contracts import L2Entry

    legacy = MemoryService()
    role_state(legacy)
    legacy.project_l3_entries([
        L2Entry("old-row", "case", "project", "old title", "old body", source_ref="case:7"),
    ], touch=True)
    snapshot = MemoryRuntimeStatePort(legacy).snapshot_state()
    assert snapshot["l2_entries"]
    selected = NativeRoleMemoryOwners.bind(native_module, pinned=True)
    port = MemoryRuntimeStatePort(selected.service, native_checkpoint_metadata=selected.checkpoint_metadata)
    old = selected.service.role_recall_ledger
    prepared = port.prepare_restore_state(snapshot)
    assert selected.service.role_recall_ledger is old and not old
    port.install_prepared_state(prepared)
    assert isinstance(selected.service.role_recall_ledger, NativeRoleRecallLedger)
    assert selected.service.role_recall_ledger is not old
    assert selected.service.result_memory_refs() == ["case:7"]
    assert port.snapshot_state()["role_recall_refs"] == {"old-row": "case:7"}
    assert "l2_entries" not in port.snapshot_state()
