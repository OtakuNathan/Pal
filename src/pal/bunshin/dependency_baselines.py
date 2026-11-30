from __future__ import annotations
from pal.bunshin.workspace_git import _git as _git
from pal.bunshin.workspace_git import _git_bytes as _git_bytes
from pal.bunshin.workspace_git import _git_is_ancestor as _git_is_ancestor
from pal.bunshin.workspace_git import _git_ref_exists as _git_ref_exists
from pal.bunshin.workspace_git import _abort_cherry_pick as _abort_cherry_pick
from pal.bunshin.workspace_git import git_changed_paths as git_changed_paths
import hashlib
import json
import subprocess
from pathlib import Path
from typing import Any, Mapping
from pal.bunshin.adapters import ARTIFACT_BUNDLE_ADAPTER, SOFTWARE_GIT_ADAPTER, artifact_tree_fingerprint
from pal.bunshin.artifacts import ArtifactRef, ContentAddressedArtifactStore
from pal.bunshin.contracts import AggregateSnapshot
from pal.bunshin.execution_models import DependencyIntegrationConflict
from pal.bunshin.execution_graph_facts import _ordered_dependency_closure
from pal.bunshin.execution_graph_facts import dependency_fingerprint
from pal.bunshin.execution_values import workspace_content_fingerprint
from pal.bunshin.skeleton import compiled_module_write_scopes
from pal.bunshin.workspace_paths import path_scope_matches


def prepare_node_dependency_baseline(
    node: AggregateSnapshot,
    node_by_id: Mapping[str, AggregateSnapshot],
    *,
    apply_candidates: bool = True,
    artifacts: ContentAddressedArtifactStore | None = None,
) -> dict[str, Any]:
    workspace = Path(str(node.payload.get("workspace_path") or ""))
    if not workspace.is_dir():
        raise ValueError(f"node workspace does not exist: {workspace}")
    adapter = str(node.payload.get("execution_adapter") or "").strip()
    if adapter not in {SOFTWARE_GIT_ADAPTER, ARTIFACT_BUNDLE_ADAPTER}:
        raise ValueError(
            "node dependency baseline has no supported bound execution adapter"
        )
    if adapter == SOFTWARE_GIT_ADAPTER and apply_candidates:
        # A process can die during Git integration, before publishing the
        # assembled checkpoint. Restart from the last completed commit.
        _abort_dependency_integration(workspace)
    if (
        adapter == SOFTWARE_GIT_ADAPTER
        and apply_candidates
        and node.state == "BLOCKED_BY_DEPS"
        and not bool(node.payload.get("module_replan_prepared"))
    ):
        declared_base = str(node.payload.get("base_sha") or "")
        if not declared_base:
            raise ValueError("blocked node has no declared Git baseline")
        _git(workspace, "reset", "--hard", declared_base)
        _git(workspace, "clean", "-fd")
    starting_head = (
        _git(workspace, "rev-parse", "HEAD").strip()
        if adapter == SOFTWARE_GIT_ADAPTER and apply_candidates
        else ""
    )
    # The durable consumer checkpoint, not the observed HEAD, bounds this
    # integration. A crash may leave completed but unpublished merge commits.
    # Their changes must still be checked, and a failed replay must discard
    # them rather than preserve an unverified intermediate tree.
    integration_base = starting_head
    if starting_head:
        pinned = node.payload.get("candidate_digest")
        if node.state == "BLOCKED_BY_DEPS" or (node.state == "STALE" and not pinned):
            pinned = node.payload.get("base_sha")
        pinned = str(pinned or "")
        if pinned:
            if not _git_is_ancestor(workspace, pinned, starting_head):
                raise ValueError("consumer workspace no longer contains its durable integration baseline")
            integration_base = pinned
    recorded_applied_digests = _recorded_applied_dependency_digests(
        node,
        workspace=workspace,
        starting_head=starting_head,
    )
    accepted_digests: list[str] = []
    output_hashes: dict[str, str] = {}
    dependency_outputs: dict[str, Any] = {}
    dependencies = _ordered_dependency_closure(node, node_by_id)
    try:
        for dependency in dependencies:
            dependency_id = dependency.aggregate_id
            if dependency.state != "ACCEPTED":
                raise ValueError(f"dependency is not accepted: {dependency_id}")
            candidate_digest = str(dependency.payload.get("candidate_digest") or "")
            if not candidate_digest:
                raise ValueError(f"accepted dependency has no candidate digest: {dependency_id}")
            if adapter == SOFTWARE_GIT_ADAPTER:
                if apply_candidates:
                    _merge_dependency_candidate(
                        workspace, dependency, consumer=node, artifacts=artifacts,
                        previously_applied=recorded_applied_digests.get(dependency_id, ""),
                    )
            elif adapter != ARTIFACT_BUNDLE_ADAPTER:
                raise ValueError(f"unsupported execution adapter: {adapter}")
            accepted_digests.append(candidate_digest)
            dependency_outputs[dependency_id] = {
                "candidate_ref": dict(dependency.payload.get("candidate_ref") or {}),
                "candidate_digest": candidate_digest,
                "output_hashes": dict(dependency.payload.get("output_hashes") or {}),
            }
            output_hashes[dependency_id] = hashlib.sha256(
                json.dumps(dict(dependency.payload.get("output_hashes") or {}), sort_keys=True).encode("utf-8")
            ).hexdigest()
        if integration_base:
            _verify_dependency_products(workspace, integration_base, dependencies)
    except BaseException:
        if integration_base:
            _rollback_dependency_integration(workspace, integration_base)
        raise
    base_digest = (
        _git(workspace, "rev-parse", "HEAD").strip()
        if adapter == SOFTWARE_GIT_ADAPTER
        else artifact_tree_fingerprint(workspace)
    )
    return {
        "base_digest": base_digest,
        "base_sha": base_digest if adapter == SOFTWARE_GIT_ADAPTER else "",
        "accepted_dependency_candidate_digests": accepted_digests,
        "dependency_output_hashes": output_hashes,
        "dependency_outputs": dependency_outputs,
        "dependency_fingerprint": dependency_fingerprint(node, node_by_id),
    }


def prepare_node_verification_baseline(
    node: AggregateSnapshot,
    node_by_id: Mapping[str, AggregateSnapshot],
    *,
    artifacts: ContentAddressedArtifactStore,
) -> dict[str, Any]:
    """Assemble accepted dependency products after the producer submits.

    Software producers work from contracts in parallel.  The Manager applies
    accepted dependency products at the checker boundary and publishes a
    new immutable checkpoint describing the assembled worktree.  The original
    implementation checkpoint remains linked for module-local diff review.
    """

    dependency_ids = {
        str(item) for item in list(node.payload.get("dependency_node_ids") or [])
    }
    candidate_ref = ArtifactRef.from_mapping(
        dict(node.payload.get("candidate_ref") or {})
    )
    candidate_digest = str(node.payload.get("candidate_digest") or "")
    if not candidate_digest:
        raise ValueError("verification baseline requires a Candidate digest")
    adapter = str(node.payload.get("execution_adapter") or "").strip()
    baseline = prepare_node_dependency_baseline(
        node,
        node_by_id,
        apply_candidates=True,
        artifacts=artifacts,
    )
    verification_digest = str(
        baseline.pop("base_sha", "") or baseline.pop("base_digest", "")
    )
    baseline.pop("base_digest", None)
    result = {
        **baseline,
        "verification_base_sha": verification_digest,
    }
    if adapter != SOFTWARE_GIT_ADAPTER or not dependency_ids:
        return result
    if verification_digest == candidate_digest:
        return result
    workspace = Path(str(node.payload.get("workspace_path") or ""))
    try:
        implementation_candidate = dict(artifacts.read_json(candidate_ref))
        review_base_sha = str(
            implementation_candidate.get("base_sha")
            or implementation_candidate.get("previous_head_sha")
            or ""
        )
        if not review_base_sha:
            raise ValueError("implementation Candidate has no Git review base")
        if _git(workspace, "rev-parse", "HEAD").strip() != verification_digest:
            raise RuntimeError("assembled verification worktree moved unexpectedly")
        candidate_tree_sha = _git(
            workspace, "rev-parse", f"{verification_digest}^{{tree}}"
        ).strip()
        baseline_tree_sha = _git(
            workspace, "rev-parse", f"{review_base_sha}^{{tree}}"
        ).strip()
        delta_patch = _git_bytes(
            workspace,
            "diff",
            "--binary",
            review_base_sha,
            verification_digest,
            "--",
        )
        assembly_key = hashlib.sha256(
            json.dumps(
                {
                    "node_run_id": node.aggregate_id,
                    "implementation_candidate_digest": candidate_digest,
                    "dependency_candidate_digests": baseline[
                        "accepted_dependency_candidate_digests"
                    ],
                },
                sort_keys=True,
            ).encode("utf-8")
        ).hexdigest()
        assembled_candidate = {
            **implementation_candidate,
            "candidate_digest": verification_digest,
            "base_sha": review_base_sha,
            "previous_head_sha": review_base_sha,
            "baseline_tree_sha": baseline_tree_sha,
            "candidate_tree_sha": candidate_tree_sha,
            "delta_patch_sha": hashlib.sha256(delta_patch).hexdigest(),
            "workspace_fingerprint": workspace_content_fingerprint(workspace),
            "changed_paths": git_changed_paths(workspace, review_base_sha),
            "candidate_key": assembly_key,
            "implementation_candidate_ref": candidate_ref.to_dict(),
            "implementation_candidate_digest": candidate_digest,
            "accepted_dependency_candidate_digests": baseline[
                "accepted_dependency_candidate_digests"
            ],
            "dependency_output_hashes": baseline["dependency_output_hashes"],
            "assembly_boundary": "verification",
        }
        child_refs = [(candidate_ref.sha256, "implementation_candidate")]
        child_refs.extend(
            (
                str(
                    dict(
                        node_by_id[node_id].payload.get("candidate_ref") or {}
                    )["sha256"]
                ),
                "accepted_dependency_candidate",
            )
            for node_id in sorted(dependency_ids)
        )
        assembled_ref = artifacts.put_json(
            assembled_candidate,
            artifact_type="GitCheckpointArtifact",
            provenance={"owner": "manager", "purpose": "verification_assembly"},
            child_refs=tuple(child_refs),
        )
    except BaseException:
        _rollback_dependency_integration(workspace, candidate_digest)
        raise
    result.update(
        {
            "implementation_candidate_ref": candidate_ref.to_dict(),
            "implementation_candidate_digest": candidate_digest,
            "candidate_ref": assembled_ref.to_dict(),
            "candidate_digest": verification_digest,
            "workspace_fingerprint": assembled_candidate[
                "workspace_fingerprint"
            ],
        }
    )
    return result


def _abort_dependency_integration(workspace: Path) -> None:
    if _git_ref_exists(workspace, "MERGE_HEAD"):
        _git(workspace, "merge", "--abort")
    _abort_cherry_pick(workspace)


def _rollback_dependency_integration(workspace: Path, head: str) -> None:
    _abort_dependency_integration(workspace)
    _git(workspace, "reset", "--hard", head)
    _git(workspace, "clean", "-fd")


def _merge_commit(workspace: Path, commit: str) -> None:
    _git(workspace, "-c", "user.name=Pal Bunshin", "-c", "user.email=bunshin@localhost",
         "-c", "rerere.enabled=false", "-c", "core.hooksPath=/dev/null",
         "merge", "--no-ff", "--no-edit", "--no-gpg-sign", "--no-autostash", commit)


def _merge_dependency_candidate(
    workspace: Path,
    dependency: AggregateSnapshot,
    *,
    consumer: AggregateSnapshot,
    artifacts: ContentAddressedArtifactStore | None,
    previously_applied: str,
) -> None:
    candidate_digest = str(dependency.payload.get("candidate_digest") or "")
    candidate_base = str(dependency.payload.get("base_sha") or "")
    if not candidate_base:
        raise ValueError(
            f"accepted dependency has no Candidate baseline: {dependency.aggregate_id}"
        )
    if not _git_is_ancestor(workspace, candidate_base, candidate_digest):
        raise ValueError(
            f"accepted dependency Candidate is not based on its declared baseline: {dependency.aggregate_id}"
        )
    if candidate_digest == candidate_base:
        _validate_unchanged_dependency_candidate(
            workspace, dependency, consumer=consumer, artifacts=artifacts,
        )
    if _git_is_ancestor(workspace, candidate_digest, "HEAD"):
        return
    # Candidate.base_sha describes the producer's assignment, not the
    # consumer's history. Merge the complete accepted product, including
    # implementation retained from earlier architecture generations.
    head = _git(workspace, "rev-parse", "HEAD").strip()
    try:
        _git(workspace, "merge-base", head, candidate_digest)
    except subprocess.CalledProcessError as exc:
        raise ValueError("accepted dependency has no common Git history with the consumer") from exc
    try:
        _merge_commit(workspace, candidate_digest)
        return
    except subprocess.CalledProcessError as exc:
        if not _git_ref_exists(workspace, "MERGE_HEAD"):
            raise
        conflict = exc
    _rollback_dependency_integration(workspace, head)
    # Legacy consumers may contain an older product as a cherry-picked tree
    # with different commit identities. Reconnect that history only if Git
    # can merge the known predecessor without changing *any* tracked bytes.
    # Never use an ours/theirs strategy to make a real conflict disappear.
    tree = _git(workspace, "rev-parse", f"{head}^{{tree}}").strip()
    for predecessor in dict.fromkeys((candidate_base, previously_applied)):
        if (not predecessor or predecessor == candidate_digest
                or not _git_is_ancestor(workspace, predecessor, candidate_digest)
                or _git_is_ancestor(workspace, predecessor, head)):
            continue
        try:
            _merge_commit(workspace, predecessor)
            if _git(workspace, "rev-parse", "HEAD^{tree}").strip() == tree:
                _merge_commit(workspace, candidate_digest)
                return
        except subprocess.CalledProcessError:
            if not _git_ref_exists(workspace, "MERGE_HEAD"):
                raise
        _rollback_dependency_integration(workspace, head)
    raise DependencyIntegrationConflict(
        "accepted dependency Candidate conflicts with the current "
        f"workspace: {dependency.aggregate_id}"
    ) from conflict


def _product_path_policy(dependency: AggregateSnapshot) -> tuple[tuple[dict[str, str], ...], frozenset[str]]:
    policy = dict(dependency.payload.get("path_policy") or {})
    scopes = compiled_module_write_scopes(policy)
    corpus = dict(policy.get("verification_corpus") or {})
    if corpus.get("kind") and corpus.get("path"):
        scopes += ({"kind": str(corpus["kind"]), "path": str(corpus["path"])},)
    protected = list(policy.get("reference_only") or [])
    if str(policy.get("contract_mode") or "file_frozen") == "file_frozen":
        protected.extend(policy.get("contract_paths") or [])
    return scopes, frozenset(str(path).replace("\\", "/").strip("/") for path in protected)


def _product_owns_path(path: str, scopes: tuple[dict[str, str], ...], protected: frozenset[str]) -> bool:
    path = path.replace("\\", "/")
    return (not any(path == item or path.startswith(item + "/") for item in protected)
            and any(path_scope_matches(path, scope) for scope in scopes))


def _changed_paths(workspace: Path, left: str, right: str) -> list[str]:
    return [path.decode("utf-8", errors="surrogateescape") for path in _git_bytes(
        workspace, "diff", "--name-only", "--no-renames", "--ignore-submodules=none", "-z", left, right, "--",
    ).split(b"\0") if path]


def _verify_dependency_products(
    workspace: Path, integration_base: str, dependencies: tuple[AggregateSnapshot, ...],
) -> None:
    if not dependencies:
        if _git(workspace, "rev-parse", "HEAD").strip() != integration_base:
            raise DependencyIntegrationConflict("consumer HEAD moved without any accepted dependencies")
        return
    # A successful Git merge (or ancestry alone) does not prove that the
    # consumer contains the exact accepted product. Verify owned paths after
    # the entire closure, since a later merge could also change an earlier
    # dependency. Include the independent verifier's durable corpus.
    products = [(dependency, *_product_path_policy(dependency)) for dependency in dependencies]
    for dependency, scopes, protected in products:
        if not scopes:
            continue
        mismatches = [path for path in _changed_paths(workspace, str(dependency.payload["candidate_digest"]), "HEAD")
                      if _product_owns_path(path, scopes, protected)]
        if mismatches:
            raise DependencyIntegrationConflict(
                f"assembled dependency product differs from acceptance: {dependency.aggregate_id}: {mismatches[:10]}"
            )
    # Legacy records without a compiled path policy cannot prove the closure's
    # complete scope. For current compiled graphs, preserve all other paths.
    if all(scopes for _, scopes, _ in products):
        unexpected = [path for path in _changed_paths(workspace, integration_base, "HEAD")
                      if not any(_product_owns_path(path, scopes, protected) for _, scopes, protected in products)]
        if unexpected:
            raise DependencyIntegrationConflict(
                f"dependency integration changed paths outside the accepted closure: {unexpected[:10]}"
            )


def _validate_unchanged_dependency_candidate(
    workspace: Path, dependency: AggregateSnapshot, *, consumer: AggregateSnapshot,
    artifacts: ContentAddressedArtifactStore | None,
) -> None:
    """Validate an accepted product whose last assignment made no changes.

    An empty assignment delta alone is insufficient: the accepted checkpoint
    must be durable, describe this exact baseline, and belong to this epoch.
    delta_patch_sha is a checksum of Git diff bytes, never an artifact reference.
    """
    if artifacts is None:
        raise ValueError("unchanged dependency requires its durable Candidate artifact")
    supplied = ArtifactRef.from_mapping(dict(dependency.payload.get("candidate_ref") or {}))
    record = artifacts.metadata_repository.read_artifact_record(supplied.sha256)
    if (record is None or not record.get("durable") or not supplied.durable
            or supplied.artifact_type != "GitCheckpointArtifact"
            or supplied != ArtifactRef.from_mapping(record)):
        raise ValueError("unchanged dependency has no matching durable Git checkpoint")
    data = artifacts.read_bytes(supplied)
    if len(data) != supplied.byte_size:
        raise ValueError("unchanged dependency checkpoint byte size is inconsistent")
    candidate = dict(json.loads(data.decode("utf-8")))
    baseline = str(dependency.payload.get("base_sha") or "")
    digest = str(dependency.payload.get("candidate_digest") or "")
    contract = str(dict(dependency.payload.get("unit_contract_ref") or {}).get("sha256") or "")
    if (dependency.workflow_id != consumer.workflow_id
            or not dependency.payload.get("epoch_id")
            or dependency.payload.get("epoch_id") != consumer.payload.get("epoch_id")
            or int(dependency.payload.get("graph_generation") or 0) <= 0
            or int(dependency.payload.get("graph_generation") or 0) != int(consumer.payload.get("graph_generation") or 0)):
        raise ValueError("unchanged dependency belongs to another execution baseline")
    expected = {
        "schema_version": "3", "node_run_id": dependency.aggregate_id,
        "candidate_digest": digest, "base_sha": baseline, "previous_head_sha": baseline,
        "architecture_base_sha": baseline, "unit_contract_hash": contract,
        "environment_fingerprint": str(dependency.payload.get("environment_fingerprint") or "default"),
    }
    if (not baseline or digest != baseline or not contract
            or any(candidate.get(key) != value for key, value in expected.items())
            or candidate.get("changed_paths") != []):
        raise ValueError("unchanged dependency checkpoint does not match its accepted node")
    # The checkpoint describes the producer boundary. An unchanged verifier
    # assembly keeps that checkpoint and stores newly accepted dependency
    # bindings on the node; those two hash maps need not be identical.
    # An unchanged assignment may still represent a complete module retained
    # from a previous generation. Its commit is merged just like any other
    # accepted product; it need not already be present in the consumer.
    tree = _git(workspace, "rev-parse", f"{baseline}^{{tree}}").strip()
    delta = _git_bytes(workspace, "diff", "--binary", baseline, digest, "--")
    if (candidate.get("baseline_tree_sha") != tree or candidate.get("candidate_tree_sha") != tree
            or delta or candidate.get("delta_patch_sha") != hashlib.sha256(delta).hexdigest()):
        raise ValueError("unchanged dependency checkpoint tree or delta evidence is inconsistent")


def _recorded_applied_dependency_digests(
    node: AggregateSnapshot,
    *,
    workspace: Path,
    starting_head: str,
) -> dict[str, str]:
    """Return durable dependency applications inherited by the current Candidate.

    A repair Candidate starts from the previous assembled verification checkpoint.
    Legacy cherry-picked products may need a history-only merge of a proven
    predecessor before merging a newer accepted commit.
    """

    verification_base = str(node.payload.get("verification_base_sha") or "")
    if (
        not starting_head
        or not verification_base
        or not _git_is_ancestor(workspace, verification_base, starting_head)
    ):
        return {}
    accepted = {
        str(item)
        for item in list(
            node.payload.get("accepted_dependency_candidate_digests") or []
        )
        if str(item)
    }
    result: dict[str, str] = {}
    for dependency_id, raw_output in dict(
        node.payload.get("dependency_outputs") or {}
    ).items():
        output = dict(raw_output) if isinstance(raw_output, Mapping) else {}
        digest = str(output.get("candidate_digest") or "")
        if digest and (not accepted or digest in accepted):
            result[str(dependency_id)] = digest
    return result
