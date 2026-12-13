"""Shared verifier workspace fixture for Bunshin submission/evidence tests."""
from __future__ import annotations

from types import SimpleNamespace

import pytest

from pal.bunshin.repository import BunshinRepository
from pal.bunshin.submission_drafts import AUTHORING_CONTRACT_VERSION
from pal.shared import BunshinInvocationPack


@pytest.fixture
def verifier(tmp_path):
    runtime = tmp_path / "runtime"
    repo = tmp_path / "repo"
    repo.mkdir()
    repository = BunshinRepository(runtime)
    lease = repository.leases.claim_lease("progress-verifier", "progress-test", ttl_seconds=300)
    workspace = {
        "runtime_root": str(runtime),
        "repo_path": str(repo),
        "write_path_scopes": [{"kind": "directory", "path": "tests/verifier"}],
        "output_policy": {"primary_artifact": "verification_submission.json"},
        "bunshin": {
            "workflow_id": "workflow-test", "invocation_id": "progress-test",
            "lease_resource_key": lease.resource_key, "fencing_token": lease.fencing_token,
            "role": "verifier", "mode": "module",
            "authoring_input_fingerprint": "candidate-current",
            "authoring_contract_version": AUTHORING_CONTRACT_VERSION,
        },
    }
    pack = BunshinInvocationPack(invocation_id="progress-test", workspace=workspace)
    return SimpleNamespace(pack=pack, runtime_root=runtime)
