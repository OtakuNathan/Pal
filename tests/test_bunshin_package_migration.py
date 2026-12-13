"""Canonical imports retain durable checkpoint and harness identities."""
from __future__ import annotations

import asyncio
import importlib
import importlib.util
import json
import pkgutil
import shutil
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace

import pytest

import pal.bunshin
from pal.bunshin.checkpoint import AgentSessionCheckpointError
from pal.bunshin.harnesses import builtin_harness_generation, single_harness_generation
from pal.bunshin.semantic_orchestration.attempt_harness_binding import HarnessBinding
from pal.bunshin.semantic_orchestration.role_checkpoints import RoleCheckpoints
from pal.bunshin.submission_drafts import SubmissionDraftContext
from pal.bunshin.verifier_tool_diagnostics import (
    capture_verifier_failure,
    record_verifier_failure,
)
from pal.shared import BunshinInvocationPack
from tests import test_bunshin_role_protocol as protocol_fixture




def test_relocated_verifier_validation_retains_real_failure_provenance():
    with capture_verifier_failure(enabled=True) as capture:
        try:
            SubmissionDraftContext.from_workspace({}, draft_kind="work_items")
        except ValueError as exc:
            record_verifier_failure(exc)
        else:
            pytest.fail("Invalid workspace unexpectedly passed validation")
    assert capture.provenance.error_type == "ValueError"
    assert capture.provenance.frames[-1].file == "submission_drafts.py"
    assert capture.provenance.frames[-1].function == "SubmissionDraftContext.from_workspace"


@pytest.fixture
def role():
    fixture = protocol_fixture.BunshinRoleProtocolTests()
    fixture.setUp()
    try:
        yield fixture
    finally:
        shutil.rmtree(fixture.runtime_root)


def legacy_pal_generation():
    current = pal_harness_spec()
    # Reconstruct the old launcher identity, without an old module or shim.
    old = replace(current, worker_argv=(*current.worker_argv[:-1], "pal.bunshin.v2.worker_main"), provider_generation="")
    return single_harness_generation(old)




