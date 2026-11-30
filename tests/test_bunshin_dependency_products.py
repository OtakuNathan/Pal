from __future__ import annotations

from dataclasses import replace
import hashlib
from pathlib import Path
import subprocess

import pytest

from pal.bunshin.adapters import SOFTWARE_GIT_ADAPTER
from pal.bunshin.artifacts import ContentAddressedArtifactStore
from pal.bunshin.contracts import AggregateSnapshot, AggregateType
from pal.bunshin.dependency_baselines import (
    prepare_node_dependency_baseline,
    prepare_node_verification_baseline,
)
from pal.bunshin.execution_models import DependencyIntegrationConflict
from pal.bunshin.repository import BunshinRepository


def git(workspace: Path, *args: str) -> str:
    return subprocess.check_output(["git", *args], cwd=workspace, text=True).strip()


def commit(workspace: Path, name: str, content: str) -> str:
    path = workspace / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content)
    git(workspace, "add", name)
    git(workspace, "commit", "-qm", name)
    return git(workspace, "rev-parse", "HEAD")


def node(name: str, workspace: Path, base: str, candidate: str, *, dependencies=(), **payload) -> AggregateSnapshot:
    return AggregateSnapshot(
        aggregate_type=AggregateType.DAG_NODE_RUN, aggregate_id=name,
        workflow_id="workflow", state="ACCEPTED" if name == "kernel" else "REVIEW_BLOCKED_BY_DEPS",
        version=1, created_at="2026-01-01T00:00:00Z", updated_at="2026-01-01T00:00:00Z",
        payload={
            "epoch_id": "epoch-2", "graph_generation": 2,
            "workspace_path": str(workspace), "execution_adapter": SOFTWARE_GIT_ADAPTER,
            "base_sha": base, "candidate_digest": candidate,
            "dependency_node_ids": list(dependencies), "environment_fingerprint": "default",
            "path_policy": {
                "implementation_scopes": [{"kind": "directory", "path": name}],
                "verification_corpus": {"kind": "directory", "path": f"tests/{name}"},
            },
            **payload,
        },
    )


@pytest.fixture
def module_history(tmp_path):
    """Two persistent module worktrees and a new shared architecture commit."""
    root = tmp_path / "architecture"
    root.mkdir()
    git(root, "init", "-q")
    git(root, "config", "user.name", "Test")
    git(root, "config", "user.email", "test@example.invalid")
    first = commit(root, "contract.txt", "architecture v1\n")
    producer, consumer = tmp_path / "producer", tmp_path / "consumer"
    git(root, "worktree", "add", "-qb", "kernel", str(producer), first)
    git(root, "worktree", "add", "-qb", "demo", str(consumer), first)
    old_product = commit(producer, "kernel/resident.cpp", "int value() { return 1; }\n")
    commit(consumer, "demo/main.cpp", "int main() { return 0; }\n")
    new_architecture = commit(root, "contract.txt", "architecture v2\n")
    return root, producer, consumer, old_product, new_architecture


@pytest.mark.parametrize("legacy_cherry_pick", [False, True])
@pytest.mark.parametrize("unchanged", [False, True])
def test_replanned_module_integrates_complete_verified_product(tmp_path, module_history, legacy_cherry_pick, unchanged):
    root, producer, consumer, old_product, architecture = module_history
    if legacy_cherry_pick:
        git(consumer, "cherry-pick", old_product)
        assert git(consumer, "rev-parse", "HEAD") != old_product
    for workspace in (producer, consumer):
        git(workspace, "merge", "--no-ff", "--no-edit", architecture)
    provider_base = git(producer, "rev-parse", "HEAD")
    consumer_base = git(consumer, "rev-parse", "HEAD")
    if unchanged:
        accepted = provider_base
    else:
        commit(producer, "kernel/resident.cpp", "int value() { return 2; }\n")
        accepted = commit(producer, "tests/kernel/verify.txt", "verified product\n")
    original = commit(consumer, "demo/report.txt", "consumer content\n")
    assert git(root, "merge-base", provider_base, consumer_base) == architecture

    repository = BunshinRepository(tmp_path / "runtime")
    artifacts = ContentAddressedArtifactStore(repository.runtime_root, repository.artifacts)
    contract = artifacts.put_json({"name": "kernel"}, artifact_type="UnitContractArtifact")
    tree = git(producer, "rev-parse", f"{provider_base}^{{tree}}")
    ref = artifacts.put_json({
        "schema_version": "3", "node_run_id": "kernel", "unit_contract_hash": contract.sha256,
        "environment_fingerprint": "default", "candidate_digest": accepted,
        "base_sha": provider_base, "previous_head_sha": provider_base,
        "architecture_base_sha": provider_base, "baseline_tree_sha": tree,
        "candidate_tree_sha": git(producer, "rev-parse", f"{accepted}^{{tree}}"),
        "changed_paths": git(producer, "diff", "--name-only", provider_base, accepted).splitlines(),
        "delta_patch_sha": hashlib.sha256(subprocess.check_output(
            ["git", "diff", "--binary", provider_base, accepted, "--"], cwd=producer,
        )).hexdigest(),
    }, artifact_type="GitCheckpointArtifact")
    provider = node("kernel", producer, provider_base, accepted,
                    candidate_ref=ref.to_dict(), unit_contract_ref=contract.to_dict(), epoch_base_sha=architecture)
    implementation = artifacts.put_json({
        "schema_version": "3", "candidate_digest": original, "base_sha": consumer_base,
    }, artifact_type="GitCheckpointArtifact")
    demo = node("demo", consumer, consumer_base, original, dependencies=("kernel",),
                candidate_ref=implementation.to_dict(), epoch_base_sha=architecture)
    nodes = {"kernel": provider, "demo": demo}

    result = prepare_node_verification_baseline(demo, nodes, artifacts=artifacts)
    head = git(consumer, "rev-parse", "HEAD")
    assert result["candidate_digest"] == result["verification_base_sha"] == head
    assert result["accepted_dependency_candidate_digests"] == [accepted]
    assert git(consumer, "merge-base", accepted, head) == accepted
    assert git(consumer, "diff", accepted, head, "--", "kernel", "tests/kernel") == ""
    assert git(consumer, "diff", original, head, "--", "demo", "contract.txt") == ""
    assert git(producer, "rev-parse", "HEAD") == accepted
    assert git(consumer, "status", "--porcelain") == ""
    # Replay at the exact file/SQLite publication boundary, then after the
    # assembled Candidate has been committed to the durable node record.
    assert prepare_node_verification_baseline(demo, nodes, artifacts=artifacts) == result
    published = replace(demo, payload={**demo.payload, **result})
    assert prepare_node_verification_baseline(published, nodes, artifacts=artifacts)["verification_base_sha"] == head
    assert git(consumer, "rev-parse", "HEAD") == head


def test_dependency_merge_recovers_interrupted_git_merge(module_history):
    _, producer, consumer, old_product, architecture = module_history
    git(producer, "merge", "--no-ff", "--no-edit", architecture)
    git(consumer, "merge", "--no-ff", "--no-edit", architecture)
    base = git(consumer, "rev-parse", "HEAD")
    accepted = git(producer, "rev-parse", "HEAD")
    provider = node("kernel", producer, old_product, accepted)
    demo = node("demo", consumer, base, base, dependencies=("kernel",))
    # Simulate termination before Git has created its merge commit.
    git(consumer, "merge", "--no-ff", "--no-commit", accepted)
    assert git(consumer, "rev-parse", "MERGE_HEAD") == accepted
    baseline = prepare_node_dependency_baseline(demo, {"kernel": provider, "demo": demo})
    assert git(consumer, "merge-base", accepted, baseline["base_sha"]) == accepted
    assert git(consumer, "status", "--porcelain") == ""
    assert subprocess.run(["git", "rev-parse", "--verify", "--quiet", "MERGE_HEAD"], cwd=consumer).returncode != 0


def test_legacy_recorded_predecessor_can_bridge_a_later_assignment_base(module_history):
    _, producer, consumer, old_product, architecture = module_history
    git(consumer, "cherry-pick", old_product)
    for workspace in (producer, consumer):
        git(workspace, "merge", "--no-ff", "--no-edit", architecture)
    original = git(consumer, "rev-parse", "HEAD")
    provider_base = commit(producer, "kernel/extra.txt", "not yet delivered\n")
    accepted = commit(producer, "kernel/resident.cpp", "int value() { return 3; }\n")
    provider = node("kernel", producer, provider_base, accepted)
    demo = node("demo", consumer, original, original, dependencies=("kernel",),
                verification_base_sha=original, accepted_dependency_candidate_digests=[old_product],
                dependency_outputs={"kernel": {"candidate_digest": old_product}})
    result = prepare_node_dependency_baseline(demo, {"kernel": provider, "demo": demo})
    assert git(consumer, "merge-base", accepted, result["base_sha"]) == accepted
    assert git(consumer, "diff", accepted, result["base_sha"], "--", "kernel") == ""
    assert git(consumer, "diff", original, result["base_sha"], "--", "demo", "contract.txt") == ""


@pytest.mark.parametrize("unexpected_path", ["kernel/resident.cpp", "unrelated.txt"])
def test_dependency_merge_cannot_silently_publish_wrong_tree(module_history, unexpected_path):
    _, producer, consumer, old_product, architecture = module_history
    git(producer, "merge", "--no-ff", "--no-edit", architecture)
    git(consumer, "merge", "--no-ff", "--no-edit", architecture)
    accepted = git(producer, "rev-parse", "HEAD")
    if unexpected_path.startswith("kernel/"):
        # An accepted ancestor is not sufficient if the owned bytes were
        # subsequently changed. Even a no-op merge must reject the mismatch.
        git(consumer, "merge", "--no-ff", "--no-edit", accepted)
        commit(consumer, unexpected_path, "not the accepted product\n")
    else:
        # A legacy full candidate must not import an unrelated historical
        # module's implementation into the current dependency closure.
        accepted = commit(producer, unexpected_path, "obsolete dependency\n")
    original = git(consumer, "rev-parse", "HEAD")
    provider = node("kernel", producer, old_product, accepted)
    demo = node("demo", consumer, original, original, dependencies=("kernel",))
    with pytest.raises(DependencyIntegrationConflict):
        prepare_node_dependency_baseline(demo, {"kernel": provider, "demo": demo})
    assert git(consumer, "rev-parse", "HEAD") == original
    assert git(consumer, "status", "--porcelain") == ""


@pytest.mark.parametrize("state", ["REVIEW_BLOCKED_BY_DEPS", "BLOCKED_BY_DEPS", "STALE"])
def test_unpublished_merge_replay_checks_against_durable_consumer_base(module_history, state):
    _, producer, consumer, old_product, architecture = module_history
    for workspace in (producer, consumer):
        git(workspace, "merge", "--no-ff", "--no-edit", architecture)
    accepted = commit(producer, "unrelated.txt", "obsolete dependency\n")
    original = git(consumer, "rev-parse", "HEAD")
    provider = node("kernel", producer, old_product, accepted)
    demo = replace(node("demo", consumer, original, original if state == "REVIEW_BLOCKED_BY_DEPS" else "",
                        dependencies=("kernel",), module_replan_prepared=True), state=state)
    # Git published its merge commit, but the Manager died before checking
    # path ownership or committing DEPENDENCIES_ACCEPTED to SQLite.
    git(consumer, "merge", "--no-ff", "--no-edit", accepted)
    assert (consumer / "unrelated.txt").exists()
    with pytest.raises(DependencyIntegrationConflict, match="outside the accepted closure"):
        prepare_node_dependency_baseline(demo, {"kernel": provider, "demo": demo})
    assert git(consumer, "rev-parse", "HEAD") == original
    assert not (consumer / "unrelated.txt").exists()
    assert git(consumer, "status", "--porcelain") == ""


@pytest.mark.parametrize("contract_mode", ["file_frozen", "review_guarded"])
def test_complete_merge_respects_current_contract_ownership(module_history, contract_mode):
    root, producer, consumer, _, _ = module_history
    frozen_architecture = commit(root, "kernel/api.hpp", "// frozen current declaration\n")
    for workspace in (producer, consumer):
        git(workspace, "merge", "--no-ff", "--no-edit", frozen_architecture)
    # The provider retained an older review-guarded implementation of this
    # header. Its last assignment only changed an ordinary implementation file.
    old_base = commit(producer, "kernel/api.hpp", "// historical guarded body\n")
    accepted = commit(producer, "kernel/resident.cpp", "int value() { return 4; }\n")
    original = git(consumer, "rev-parse", "HEAD")
    provider = node("kernel", producer, old_base, accepted,
                    path_policy={"contract_mode": contract_mode, "contract_paths": ["kernel/api.hpp"],
                                 "implementation_scopes": [{"kind": "directory", "path": "kernel"}]})
    demo = node("demo", consumer, original, original, dependencies=("kernel",))
    if contract_mode == "file_frozen":
        with pytest.raises(DependencyIntegrationConflict, match="outside the accepted closure"):
            prepare_node_dependency_baseline(demo, {"kernel": provider, "demo": demo})
        assert git(consumer, "rev-parse", "HEAD") == original
        assert (consumer / "kernel/api.hpp").read_text() == "// frozen current declaration\n"
    else:
        prepare_node_dependency_baseline(demo, {"kernel": provider, "demo": demo})
        assert (consumer / "kernel/api.hpp").read_text() == "// historical guarded body\n"
