from __future__ import annotations

import asyncio
from pathlib import Path
from unittest.mock import patch

import pytest

from pal.bunshin.catalog import BunshinCatalogService
from pal.bunshin.contracts import ActionEnvelope, AggregateType
from tests.legacy_host.role.llm_admission import authorize_role_request
from pal.bunshin.orchestration import BunshinOutboxProcessor
from pal.bunshin.profiles import BunshinProfileRegistry, resolve_pinned_bunshin_pack
from pal.bunshin.semantic_orchestration.role_inputs import _role_mode_profile_payload
from pal.bunshin.service import BunshinWorkflowService
from pal.bunshin.workflow_capabilities import (
    BunshinCapabilitiesBunshinPublicProviderStartWorkflowInput as StartInput,
    BunshinPublicProvider,
)
from pal.bunshin.workflow_control import reconcile_control_requests
from pal.execution.contracts import CapabilityCall
from pal.foundation import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.shared import RuntimeStatus
from pal.shared.messages import BunshinInvocationPack


ROUTE = {"channel_id": "test", "channel_kind": "socket", "reply_target": {"session_id": "test"}}
ENDPOINTS = {"architect": "openai-plan", "reviewer": "openai-review",
             "implementation": "openai-code", "verifier": "openai-verify"}


@pytest.fixture
def service(tmp_path):
    root = tmp_path / "runtime"
    root.mkdir()
    database = PalV2Database(root / "pal.sqlite3")
    models = (LLMEndpointModel, PalRuntimeSettingModel)
    try:
        with database.peewee_db.bind_ctx(models):
            database.peewee_db.create_tables(models)
            for model in ("plan", "review", "code", "verify", "default", "disabled"):
                LLMEndpointRepository().upsert(
                    provider="openai", model_id=model, wire_shape="openai_completion",
                    base_url="http://provider.invalid/v1", auth_kind="local_provider_auth",
                    credential_ref="", context_window=8192, max_output_tokens=512,
                    thinking_levels_blob=["off"], default_thinking_level="off",
                    enabled=model != "disabled",
                )
            RuntimeSettingRepository().set_active_llm_endpoint_id("openai-default")
            yield BunshinWorkflowService(root)
    finally:
        database.close()


def request(service, title, *, mode="planned", general=False, **changes):
    repo = service.runtime_root.parent / title
    if not general:
        repo.mkdir(exist_ok=True)
        (repo / "app.py").write_text("print('hello')\n")
    return {
        "title": title, "profile": "general.generic" if general else "software_engineering.v2_coder",
        "workspace": {"kind": "managed_git"} if general else {
            "kind": "existing_repo", "repo_path": str(repo), "primary_language": "python",
        },
        "goal": "Write a report", "task_spec": {"objective": "Write a report"},
        "execution_mode": mode, "delivery_binding": ROUTE, **changes,
    }


def snapshot(service, workflow_id):
    return service.repository.snapshots.read_snapshot(AggregateType.WORKFLOW, workflow_id)


def binding(service, workflow_id):
    return service.artifacts.read_json(snapshot(service, workflow_id).payload["family_binding_ref"])


def test_planned_workflow_endpoint_override_is_pinned_and_isolated(service):
    catalog = BunshinCatalogService(service.runtime_root)
    catalog.set_profile_override(profile="software_engineering.v2_architect",
                                 changes={"preferred_endpoint_id": "openai-default"})
    initial_generation = catalog.snapshot()["generation"]
    first = service.start_workflow(request(service, "first", role_endpoints=ENDPOINTS))
    assert first["role_endpoints"] == ENDPOINTS
    assert catalog.snapshot()["generation"] == initial_generation
    task = service.repository.snapshots.read_snapshot(AggregateType.TASK, first["task_id"])
    task_binding = service.artifacts.read_json(task.payload["family_binding_ref"])
    assert task_binding["role_bindings"]["architect"]["role_profile"]["preferred_endpoint_id"] == "openai-default"

    second = service.start_workflow(request(service, "second", role_endpoints={"implementation": "openai-plan"}))
    assert second["role_endpoints"] == {"architect": "openai-default", "reviewer": None,
                                         "implementation": "openai-plan", "verifier": None}
    # A later catalog mutation and resident switch must not alter the first
    # workflow or the packs reconstructed after the Manager restarts.
    catalog.set_profile_override(profile="software_engineering.v2_architect",
                                 changes={"preferred_endpoint_id": "openai-review"})
    RuntimeSettingRepository().set_active_llm_endpoint_id("openai-review")
    recovered = BunshinWorkflowService(service.runtime_root)
    assert recovered.workflow_status(first["workflow_id"])["role_endpoints"] == ENDPOINTS
    assert recovered.workflow_status(second["workflow_id"])["role_endpoints"] == second["role_endpoints"]
    frozen = binding(recovered, first["workflow_id"])
    for role, endpoint in ENDPOINTS.items():
        profile = frozen["role_bindings"][role]["role_profile"]
        pack = resolve_pinned_bunshin_pack(
            BunshinInvocationPack(invocation_id=f"{role}-recovery", bunshin_profile=profile["canonical_profile_id"]),
            profile_payload=profile, family_payload=frozen,
        )
        assert pack.metadata["preferred_endpoint_id"] == endpoint
        with pytest.raises(PermissionError, match="does not allow"):
            authorize_role_request(pack.metadata, {"endpoint_id": "openai-default"})
    assert BunshinProfileRegistry(runtime_root=service.runtime_root).get("software_engineering.v2_coder").preferred_endpoint_id == ""


@pytest.mark.parametrize("general,with_verifier", [(False, True), (True, False), (True, True)])
def test_direct_workflow_binds_endpoints_after_role_selection(service, general, with_verifier):
    endpoints = {"implementation": "openai-code"}
    if with_verifier:
        endpoints["verifier"] = "openai-verify"
    roles = {"verifier": "general.verifier"} if general and with_verifier else {}
    result = service.start_workflow(request(service, "direct", mode="direct", general=general,
                                            role_overrides=roles, role_endpoints=endpoints))
    assert result["role_endpoints"] == endpoints
    assert service.workflow_status(result["workflow_id"])["role_endpoints"] == endpoints
    frozen = binding(service, result["workflow_id"])
    assert frozen["role_bindings"]["architect"]["participant"] == "null"
    assert frozen["role_bindings"]["reviewer"]["participant"] == "null"
    if not with_verifier:
        assert frozen["role_bindings"]["verifier"]["participant"] == "null"
    for role, endpoint in endpoints.items():
        profile = _role_mode_profile_payload(frozen["role_bindings"][role]["role_profile"],
                                             mode="produce" if role == "implementation" else "module",
                                             execution_mode="direct")
        pack = resolve_pinned_bunshin_pack(
            BunshinInvocationPack(invocation_id=role, bunshin_profile=profile["canonical_profile_id"]),
            profile_payload=profile, family_payload=frozen,
        )
        assert pack.metadata["preferred_endpoint_id"] == endpoint


@pytest.mark.parametrize("mode,general,endpoints,roles,error", [
    ("planned", False, {"coder": "openai-code"}, {}, "unknown role"),
    ("planned", False, {"architect": "does-not-exist"}, {}, "unknown or disabled"),
    ("planned", False, {"architect": "openai-disabled"}, {}, "unknown or disabled"),
    ("planned", False, {"architect": ""}, {}, "non-empty"),
    ("planned", False, {"architect": None}, {}, "non-empty"),
    ("planned", False, ["openai-plan"], {}, "must be an object"),
    ("direct", False, {"architect": "openai-plan"}, {}, "no bound participant"),
    ("direct", False, {"verifier": "openai-verify"}, {"verifier": None}, "no bound participant"),
    ("direct", True, {"verifier": "openai-verify"}, {}, "no bound participant"),
    ("direct", True, {"implementation": "openai-code"}, {"implementation": None}, "no bound participant"),
])
def test_invalid_endpoint_overrides_do_not_create_task(service, mode, general, endpoints, roles, error):
    with pytest.raises(ValueError, match=error):
        service.start_workflow(request(service, "invalid", mode=mode, general=general,
                                        role_endpoints=endpoints, role_overrides=roles))
    assert not service.repository.search.search_tasks()


def test_public_direct_start_preserves_requested_endpoint(service):
    data = request(service, "public direct", mode="direct", general=True, role_endpoints={"implementation": "openai-code"})
    data.pop("delivery_binding")
    args = StartInput.model_validate(data).model_dump()
    provider = BunshinPublicProvider(service.runtime_root, wake_manager=lambda: None,
                                     manager_request=lambda method, params: service.start_workflow(params))
    with patch.object(provider, "_capture_delivery_binding", return_value=ROUTE):
        result = provider.start_workflow(CapabilityCall(name="op_bunshin_start_workflow", args=args, meta={"actor_id": "pal"}))
    assert result.status == RuntimeStatus.OK, result.llm_text
    assert result.structured["role_endpoints"] == {"implementation": "openai-code"}


def test_status_remains_available_if_frozen_binding_is_missing(service):
    created = service.start_workflow(request(service, "missing binding", role_endpoints=ENDPOINTS))
    ref = snapshot(service, created["workflow_id"]).payload["family_binding_ref"]
    record = service.repository.artifacts.read_artifact_record(ref["sha256"])
    Path(record["storage_path"]).unlink()
    status = service.workflow_status(created["workflow_id"])
    assert status["status"] == "ok"
    assert status["role_endpoints_unavailable"] is True
    assert "role_endpoints" not in status


@pytest.mark.parametrize("override", [None, {}, {"architect": "openai-code"}])
def test_cancelled_plan_recovery_preserves_explicit_model_selection(service, override):
    created = service.start_workflow(request(service, "cancelled plan", role_endpoints=ENDPOINTS))
    wid = created["workflow_id"]
    service.control_workflow(workflow_id=wid, command="cancel", actor="pal", source_channel="test")
    reconcile_control_requests(service.repository, wid)
    assert snapshot(service, wid).state == "CANCELLED"
    BunshinCatalogService(service.runtime_root).set_profile_override(
        profile="software_engineering.v2_architect", changes={"preferred_endpoint_id": "openai-default"})
    reopened = service.start_workflow({"task_id": created["task_id"], "restart_cancelled_plan": True,
                                      **({"role_endpoints": override} if override is not None else {})})
    expected = ENDPOINTS if override is None else {
        "architect": override.get("architect", "openai-default"), "reviewer": None,
        "implementation": None, "verifier": None,
    }
    assert reopened["role_endpoints"] == expected
    assert service.workflow_status(wid)["role_endpoints"] == ENDPOINTS


def test_direct_execution_replacement_reuses_frozen_endpoint_binding(service):
    endpoints = {"implementation": "openai-code", "verifier": "openai-verify"}
    created = service.start_workflow(request(service, "restart", mode="direct", role_endpoints=endpoints))
    wid = created["workflow_id"]
    repo = service.repository
    original = snapshot(service, wid)
    repo.transitions.dispatch(ActionEnvelope(action_type="START_WORKFLOW", workflow_id=wid,
        aggregate_type=AggregateType.WORKFLOW, aggregate_id=wid, actor="test",
        expected_version=original.version, idempotency_key="start"))
    processor = BunshinOutboxProcessor(service)
    processor._route_workflow({"aggregate_type": "workflow", "aggregate_id": wid,
                               "workflow_id": wid, "effect_key": "route", "payload": {}})
    # Change the defaults before the manager creates the replacement.
    BunshinCatalogService(service.runtime_root).set_profile_override(
        profile="software_engineering.v2_coder", changes={"preferred_endpoint_id": "openai-default"})
    service.restart_execution_from_architecture(workflow_id=wid, actor="pal", source_channel="test", reason="retry")
    reconcile_control_requests(repo, wid)
    node = next(n for n in repo.queries.list_workflow_snapshots(wid) if n.aggregate_type == AggregateType.DAG_NODE_RUN)
    repo.transitions.dispatch(ActionEnvelope(action_type="CANCEL_CONFIRMED", workflow_id=wid,
        aggregate_type=node.aggregate_type, aggregate_id=node.aggregate_id, actor="test", expected_version=node.version))
    reconcile_control_requests(repo, wid)
    effects = repo.outbox_claims.claim_outbox(processor.dispatcher.worker_id, limit=100)
    replacement = next(effect for effect in effects if effect["effect_type"] == "start_replacement_workflow_from_architecture")
    assert asyncio.run(processor.dispatcher._process_effect(replacement)) == "completed"
    source = snapshot(service, wid)
    replacement_id = source.payload["replacement_workflow_id"]
    assert snapshot(service, replacement_id).payload["family_binding_ref"] == original.payload["family_binding_ref"]
    assert service.workflow_status(replacement_id)["role_endpoints"] == endpoints
