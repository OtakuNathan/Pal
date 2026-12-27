"""Exercise the native worker's real bubblewrap launch with migrated task paths."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

from pal.bunshin.sandbox import NativeRoleSandbox, build_sandboxed_runner_invocation
from pal.shared import BunshinInvocationPack


@pytest.mark.skipif(not shutil.which("bwrap"), reason="requires Linux bubblewrap")
@pytest.mark.parametrize("profile,archive", [("proactive_worker", True), ("proactive_worker", False), ("generic", False)])
def test_native_role_projects_only_scheduled_worktree_and_frozen_inputs(tmp_path, monkeypatch, profile, archive):
    host = tmp_path / "host"
    owner = host / "sidecars/bunshin"
    tree = owner / "data/bunshin/repos/task/worktree"
    (tree / "english_learning").mkdir(parents=True)
    (tree / "english_learning/mastery.jsonl").write_text("working")
    (host / "data/conversation-history").mkdir(parents=True)
    (host / "data/conversation-history/day.jsonl").write_text("live")
    (host / "data/private").write_text("private")
    (owner / "proactive/english_learning").mkdir(parents=True)
    (owner / "proactive/english_learning/mastery.jsonl").write_text("canonical")
    (host / "data/english_learning").symlink_to(owner / "proactive/english_learning")
    occurrence = "wf_proactive_" + "c" * 64
    frozen = owner / "data/bunshin/scheduled-inputs" / occurrence / "conversation-history"
    frozen.mkdir(parents=True)
    (frozen / "day.jsonl").write_text("frozen")
    root = owner / "role"
    root.mkdir()
    binary = tmp_path / "native/pal-native"
    binary.parent.mkdir()
    binary.touch()
    libs = tmp_path / "language"
    libs.mkdir()
    monkeypatch.setenv("PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT", str(tmp_path / "scratch"))
    pack = BunshinInvocationPack(
        invocation_id="quiz", profile_name=profile, bunshin_profile=profile,
        workspace={"repo_path": str(tree), **({"scheduled_archive_snapshot": occurrence} if archive else {})},
        metadata={"sandbox": {"enabled": True, "backend": "bwrap", "run_id": "quiz"}},
    )
    probe = """
from pathlib import Path
import sys
host, owner = map(Path, sys.argv[1:3])
assert not (host / 'data/private').exists()
for root in (host, owner, Path.home() / '.pal'):
    data = root / 'data/english_learning'
    history = root / 'data/conversation-history/day.jsonl'
    if sys.argv[3] == 'proactive_worker':
        assert data.resolve(strict=True) == Path.cwd() / 'english_learning'
        assert (data / 'mastery.jsonl').read_text() == 'working'
        (data / 'quiz').write_text('saved')
    else:
        assert not data.exists()
    if sys.argv[4] == 'True':
        assert history.read_text() == 'frozen'
        try:
            history.write_text('changed')
        except OSError:
            pass
        else:
            raise AssertionError('writable archive')
    else:
        assert not history.exists()
"""
    args, env = build_sandboxed_runner_invocation(
        runtime_root=owner, pack=pack, role_runtime=False,
        native_role=NativeRoleSandbox(root, binary, Path(sys.executable), (libs,)),
        argv=["/usr/bin/python3", "-c", probe, str(host), str(owner), profile, str(archive)],
        env={"PATH": os.defpath},
    )
    subprocess.run(args, env=env, check=True, timeout=15)
    assert (tree / "english_learning/quiz").exists() == (profile == "proactive_worker")
    assert not (owner / "proactive/english_learning/quiz").exists()


def test_frozen_legacy_task_captures_current_sidecar_checkout(tmp_path, monkeypatch):
    from pal.bunshin import service
    from pal.bunshin.contracts import AggregateType
    from pal.bunshin.direct_execution import prepare_direct_execution
    from pal.bunshin.scheduled_workflows import start_scheduled_run

    owner = tmp_path / "sidecars/bunshin"
    svc = service.BunshinWorkflowService(owner)
    old = tmp_path / "proactive"
    old.mkdir()
    with monkeypatch.context() as legacy:
        legacy.setattr(service, "portable_workspace", lambda value: dict(value, repo_path=str(old)))
        svc.create_task({"task_id": "__PROACTIVE__", "title": "__PROACTIVE__", "objective": "Quiz",
                         "profile": "general.proactive_worker", "workspace": {"kind": "managed_git"}})
    task = svc.repository.snapshots.read_snapshot(AggregateType.TASK, "__PROACTIVE__")
    original = svc.artifacts.read_json(task.payload["task_revision_ref"])
    assert original["workspace"]["repo_path"] == str(old)
    data = owner / "proactive/english_learning"
    data.mkdir(parents=True, exist_ok=True)
    (data / "mastery.jsonl").write_text("current")
    result = start_scheduled_run(svc, {"run_id": "migrated-quiz", "goal": "Read mastery.jsonl"})
    workflow = svc.repository.snapshots.read_snapshot(AggregateType.WORKFLOW, result["workflow_id"])
    request = service.workflow_request_from_snapshot(svc, workflow)
    manifest = prepare_direct_execution(svc, workflow.workflow_id, request)
    snapshot = svc.artifacts.read_json(manifest.to_dict())
    assert subprocess.check_output(["git", "-C", str(owner / "proactive"), "show",
                                    snapshot["base_commit_sha"] + ":english_learning/mastery.jsonl"]) == b"current"
    assert not list(old.iterdir())
    assert svc.artifacts.read_json(task.payload["task_revision_ref"]) == original
