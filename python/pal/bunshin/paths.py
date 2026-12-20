from __future__ import annotations

import fcntl
from contextlib import contextmanager
import hashlib
import json
import os
import re
import shutil
import subprocess
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Iterator, Mapping
from uuid import uuid4


_UNSAFE_COMPONENT = re.compile(r"[^A-Za-z0-9._-]+")
_UNSAFE_REF_COMPONENT = re.compile(r"[^A-Za-z0-9._-]+")


def workflow_memory_base(runtime_root: Path) -> Path:
    """Address the Memory generation grant, never the Manager's private DB."""
    root = Path(runtime_root)
    grant = os.environ.get("PAL_MEMORY_STORE")
    if not grant or os.environ.get("PAL_PLUGIN_STATE") != str(root):
        return root
    memory = Path(grant)
    if not memory.is_absolute() or memory.name != "memory" or memory.resolve(strict=True) != memory or not memory.is_dir():
        raise ValueError("Invalid workflow memory grant")
    return memory.parent


class BunshinRuntimeBusy(RuntimeError):
    """Another lifecycle operation owns the Bunshin runtime."""


def bunshin_data_root(runtime_root: Path) -> Path:
    return Path(runtime_root) / "data" / "bunshin"


@contextmanager
def bunshin_runtime_ownership(runtime_root: Path) -> Iterator[None]:
    """Hold exclusive Manager or cutover ownership across runtime directory swaps."""

    lock_path = bunshin_data_root(runtime_root).with_name(".bunshin-lifecycle.lock")
    lock_path.parent.mkdir(parents=True, exist_ok=True)
    with lock_path.open("a+b") as stream:
        try:
            fcntl.flock(stream.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise BunshinRuntimeBusy("Bunshin runtime is owned by a Manager or cutover in progress") from exc
        yield


def bunshin_archive_cutover_marker(runtime_root: Path) -> Path:
    return bunshin_data_root(runtime_root).with_name(".bunshin-archive-cutover.json")


def require_bunshin_archive_cutover_complete(runtime_root: Path) -> None:
    if bunshin_archive_cutover_marker(runtime_root).exists():
        raise RuntimeError("Bunshin archive cutover is pending. Rerun pal setup --upgrade.")


def artifact_store_root(runtime_root: Path) -> Path:
    return bunshin_data_root(runtime_root) / "artifacts" / "sha256"


def runtime_spool_root(runtime_root: Path) -> Path:
    return bunshin_data_root(runtime_root) / "runtime"


def invocation_root(runtime_root: Path) -> Path:
    return runtime_spool_root(runtime_root) / "invocations"


def role_session_attempt_directory(runtime_root: Path, session_id: str, attempt_id: str) -> Path:
    attempt = "".join(character if character.isalnum() or character in {"-", "_"} else "_" for character in attempt_id)
    return invocation_root(runtime_root) / session_id / "session-attempts" / attempt


def role_workspace_root(runtime_root: Path) -> Path:
    return runtime_spool_root(runtime_root) / "role-workspaces"


def role_run_id(invocation_id: str) -> str:
    """Return the process/workspace identity derived from one invocation."""

    normalized = str(invocation_id).strip()
    return f"run_{normalized.removeprefix('inv_')[:16]}"


# A socket address holds 107 bytes, and the resident binds
# ``<root>/data/control/config.sock`` when it starts: a role's root has to be short.
RESIDENT_CONTROL_SOCKET = "data/control/config.sock"
SOCKET_ADDRESS_LIMIT = 107


def role_roots_root(runtime_root: Path) -> Path:
    # The sidecar's private root already supplies the per-plugin namespace.
    # Keep the assignment's socket addresses short, even after moving stores.
    if runtime_root.parent.name == "sidecars" or str(runtime_root) == "/pal/state":
        return runtime_root / "roles"
    return runtime_spool_root(runtime_root) / "role-roots"


def role_runtime_root(runtime_root: Path, invocation_id: str) -> Path:
    """The private root of the resident that runs one role session.

    Per session, like the role workspace: a later attempt of the session starts
    on the same root, where the resident restores its own checkpoint. What the
    root holds is written each time it is built for an attempt (`role_root`).

    A root that cannot hold the resident's sockets is refused here, by name:
    it is never placed somewhere else, and no later step discovers it.
    """

    root = role_roots_root(runtime_root) / role_run_id(invocation_id)
    if len(str(root).encode("utf-8")) + 1 + len(RESIDENT_CONTROL_SOCKET) > SOCKET_ADDRESS_LIMIT:
        raise ValueError(f"role runtime root cannot hold the resident's sockets: {root}")
    return root


def cleanup_role_runtime(
    runtime_root: Path,
    *,
    invocation_id: str,
) -> tuple[str, ...]:
    """Delete terminal, reproducible runtime state for one role session.

    Invocation/session rows and durable artifacts remain the audit authority.
    These directories only contain attempt-local logs, staging areas, build
    scratch, disposable role-workspace clones, and the private root a role's
    resident ran on.
    """

    normalized = str(invocation_id).strip()
    if not normalized or _path_component(normalized, fallback="") != normalized:
        raise ValueError(f"invalid role invocation id: {invocation_id!r}")
    candidates = (
        invocation_root(runtime_root) / normalized,
        role_workspace_root(runtime_root) / role_run_id(normalized),
        # Spelled out rather than through role_runtime_root: a root too long to
        # hold a resident was never built, and must not fail this cleanup.
        role_roots_root(runtime_root) / role_run_id(normalized),
    )
    removed: list[str] = []
    for candidate in candidates:
        if not candidate.exists() and not candidate.is_symlink():
            continue
        if candidate.is_symlink() or candidate.is_file():
            candidate.unlink()
        else:
            shutil.rmtree(candidate)
        removed.append(str(candidate))
    return tuple(removed)


def reconcile_role_runtime_spool(
    runtime_root: Path,
    *,
    resumable_session_ids: set[str],
) -> tuple[str, ...]:
    """Remove terminal or orphaned role runtime trees after Manager restart."""

    resumable = {str(item) for item in resumable_session_ids}
    resumable_runs = {role_run_id(item) for item in resumable}
    removed: list[str] = []
    for root, retained, prefix in (
        (invocation_root(runtime_root), resumable, "inv_"),
        (role_workspace_root(runtime_root), resumable_runs, "run_"),
        (role_roots_root(runtime_root), resumable_runs, "run_"),
    ):
        if not root.is_dir():
            continue
        for candidate in root.iterdir():
            if not candidate.name.startswith(prefix) or candidate.name in retained:
                continue
            if candidate.is_symlink() or candidate.is_file():
                candidate.unlink()
            else:
                shutil.rmtree(candidate)
            removed.append(str(candidate))
    return tuple(sorted(removed))


def artifact_epoch_root(runtime_root: Path) -> Path:
    return runtime_spool_root(runtime_root) / "artifact-epochs"


def workflow_runtime_root(runtime_root: Path, workflow_id: str) -> Path:
    normalized = str(workflow_id).strip()
    if not normalized or _path_component(normalized, fallback="") != normalized:
        raise ValueError(f"invalid workflow id: {workflow_id!r}")
    return artifact_epoch_root(runtime_root) / normalized


def cleanup_workflow_runtime(
    runtime_root: Path,
    *,
    workflow_id: str,
) -> tuple[str, ...]:
    """Delete workflow-owned scratch that is reproducible from durable state."""

    candidate = workflow_runtime_root(runtime_root, workflow_id)
    if not candidate.exists() and not candidate.is_symlink():
        return ()
    if candidate.is_symlink() or candidate.is_file():
        candidate.unlink()
    else:
        shutil.rmtree(candidate)
    return (str(candidate),)


def verification_scratch_root(runtime_root: Path) -> Path:
    return runtime_spool_root(runtime_root) / "verification"


def standalone_review_root(runtime_root: Path) -> Path:
    return runtime_spool_root(runtime_root) / "standalone-reviews"


def deliverable_root(runtime_root: Path) -> Path:
    return bunshin_data_root(runtime_root) / "deliverables"


def plan_revision_root(
    runtime_root: Path,
    *,
    repository_layout: Mapping[str, Any],
    workflow_id: str,
    revision_id: str,
) -> Path:
    layout = dict(repository_layout or {})
    project_key = _path_component(str(layout.get("project_key") or "project"), fallback="project")
    workflow_key = _path_component(
        str(layout.get("workflow_key") or _workflow_key("workflow", workflow_id)),
        fallback=f"workflow-{_short_hash(workflow_id)}",
    )
    revision_key = _short_key(revision_id, prefix="revision")
    return bunshin_data_root(runtime_root) / "plan_revisions" / project_key / workflow_key / revision_key


@dataclass(frozen=True)
class ProjectGitLayout:
    project_name: str
    project_key: str
    project_root: Path
    common_git_dir: Path
    workflow_name: str
    workflow_key: str
    workflow_branch: str

    @property
    def workflow_worktree_root(self) -> Path:
        return self.project_root / "worktrees" / self.workflow_key

    @property
    def workflow_metadata_root(self) -> Path:
        return self.project_root / "workflows" / self.workflow_key

    @property
    def workspace_snapshot_marker(self) -> Path:
        return self.workflow_metadata_root / "workspace_snapshot_ref.json"

    @property
    def branch_namespace(self) -> str:
        return self.workflow_branch.removesuffix("/main")

    def architecture_worktree(self, revision_name: str = "") -> Path:
        """Return the workflow-lifetime Architecture worktree.

        Architecture revisions are commits on one branch, not separate
        workspaces.  ``revision_name`` remains accepted so callers do not need
        to invent a second workspace identity while dispatching a revision.
        """

        return self.workflow_worktree_root / "architecture"

    def architecture_branch(self, revision_name: str = "") -> str:
        """Return the workflow-lifetime Architecture branch."""

        return f"{self.branch_namespace}/architecture"

    def module_worktree(self, module_name: str) -> Path:
        """Return the workflow-lifetime worktree owned by one Module identity."""

        return (
            self.workflow_worktree_root
            / "modules"
            / _path_component(module_name, fallback="module")
        )

    def module_branch(self, module_name: str) -> str:
        """Return the workflow-lifetime branch owned by one Module identity."""

        return (
            f"{self.branch_namespace}/module/"
            f"{_ref_component(module_name, fallback='module')}"
        )

    def to_artifact_dict(self) -> dict[str, str]:
        return {
            "project_name": self.project_name,
            "project_key": self.project_key,
            "workflow_name": self.workflow_name,
            "workflow_key": self.workflow_key,
            "workflow_branch": self.workflow_branch,
        }


def resolve_project_git_layout(
    runtime_root: Path,
    *,
    workspace: Mapping[str, Any],
    workflow_id: str,
    workflow_name: str,
    stored_layout: Mapping[str, Any] | None = None,
) -> ProjectGitLayout:
    stored = dict(stored_layout or {})
    source_key = _workspace_source_key(workspace)
    project_name = str(stored.get("project_name") or _project_name(workspace)).strip()
    preferred_key = str(stored.get("project_key") or _path_component(project_name, fallback="project"))
    repos_root = bunshin_data_root(runtime_root) / "repos"
    if stored.get("project_key") and not str(workspace.get("repo_path") or workspace.get("cwd") or "").strip():
        existing_source_key = _project_marker_source_key(repos_root / _path_component(preferred_key, fallback="project"))
        if existing_source_key:
            source_key = existing_source_key
    project_key = _select_project_key(
        repos_root,
        preferred_key=preferred_key,
        project_name=project_name,
        source_key=source_key,
    )
    project_root = repos_root / project_key
    project_root.mkdir(parents=True, exist_ok=True)
    _write_project_marker(
        project_root,
        project_name=project_name,
        project_key=project_key,
        source_key=source_key,
    )
    resolved_workflow_name = str(stored.get("workflow_name") or workflow_name or project_name).strip()
    workflow_key = str(stored.get("workflow_key") or _workflow_key(resolved_workflow_name, workflow_id))
    workflow_branch = str(stored.get("workflow_branch") or f"bunshin/{workflow_key}/main")
    return ProjectGitLayout(
        project_name=project_name,
        project_key=project_key,
        project_root=project_root,
        common_git_dir=project_root / "project.git",
        workflow_name=resolved_workflow_name,
        workflow_key=workflow_key,
        workflow_branch=workflow_branch,
    )


def cleanup_workflow_worktrees(
    runtime_root: Path,
    *,
    repository_layout: Mapping[str, Any],
) -> tuple[str, ...]:
    """Remove every internal worktree owned by one terminal workflow.

    Delivery checkouts live outside this layout and are intentionally retained.
    The shared bare repository and content-addressed artifacts are also retained.
    """

    layout = resolve_project_git_layout(
        runtime_root,
        workspace={},
        workflow_id="",
        workflow_name=str(repository_layout.get("workflow_name") or "workflow"),
        stored_layout=repository_layout,
    )
    root = layout.workflow_worktree_root.resolve()
    removed: list[str] = []
    if layout.common_git_dir.is_dir():
        listed = subprocess.run(
            [
                "git",
                f"--git-dir={layout.common_git_dir}",
                "worktree",
                "list",
                "--porcelain",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
        if listed.returncode != 0:
            raise RuntimeError(
                listed.stderr or listed.stdout or "failed to enumerate workflow worktrees"
            )
        for line in listed.stdout.splitlines():
            if not line.startswith("worktree "):
                continue
            worktree = Path(line.removeprefix("worktree ").strip()).resolve()
            if worktree != root and not worktree.is_relative_to(root):
                continue
            retired = subprocess.run(
                [
                    "git",
                    f"--git-dir={layout.common_git_dir}",
                    "worktree",
                    "remove",
                    "--force",
                    str(worktree),
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                check=False,
            )
            if retired.returncode != 0:
                raise RuntimeError(
                    retired.stderr
                    or retired.stdout
                    or f"failed to retire workflow worktree {worktree}"
                )
            removed.append(str(worktree))
        subprocess.run(
            ["git", f"--git-dir={layout.common_git_dir}", "worktree", "prune"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
    shutil.rmtree(layout.workflow_worktree_root, ignore_errors=True)
    shutil.rmtree(layout.workflow_metadata_root, ignore_errors=True)
    return tuple(sorted(removed))


def inferred_project_name(workspace: Mapping[str, Any]) -> str:
    return _project_name(workspace)


@contextmanager
def project_git_layout_lock(layout: ProjectGitLayout) -> Iterator[None]:
    lock_path = layout.project_root / ".git-layout.lock"
    lock_path.parent.mkdir(parents=True, exist_ok=True)
    with lock_path.open("a+", encoding="utf-8") as stream:
        fcntl.flock(stream.fileno(), fcntl.LOCK_EX)
        try:
            yield
        finally:
            fcntl.flock(stream.fileno(), fcntl.LOCK_UN)


def _project_name(workspace: Mapping[str, Any]) -> str:
    explicit = str(workspace.get("project_name") or "").strip()
    if explicit:
        return explicit
    source = str(workspace.get("repo_path") or workspace.get("cwd") or "").strip()
    if source:
        name = Path(source).expanduser().name
        if name.endswith(".git"):
            name = name[:-4]
        if name:
            return name
    return "project"


def _workspace_source_key(workspace: Mapping[str, Any]) -> str:
    source = str(workspace.get("repo_path") or workspace.get("cwd") or "").strip()
    if source:
        return os.path.realpath(Path(source).expanduser())
    return f"new-project:{_project_name(workspace)}"


def _select_project_key(
    repos_root: Path,
    *,
    preferred_key: str,
    project_name: str,
    source_key: str,
) -> str:
    preferred = _path_component(preferred_key, fallback="project")
    candidate = repos_root / preferred
    if _project_root_matches(candidate, source_key=source_key):
        return preferred
    suffix = hashlib.sha256(source_key.encode("utf-8")).hexdigest()[:8]
    disambiguated = _path_component(f"{preferred}-{suffix}", fallback=f"project-{suffix}")
    target = repos_root / disambiguated
    if _project_root_matches(target, source_key=source_key):
        return disambiguated
    raise ValueError(
        f"project repository path collision for {project_name!r}; "
        f"both {candidate} and {target} belong to different sources"
    )


def _project_root_matches(path: Path, *, source_key: str) -> bool:
    if not path.exists():
        return True
    marker = path / "project.json"
    if not marker.is_file():
        return False
    try:
        payload = json.loads(marker.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    return str(payload.get("source_key") or "") == source_key


def _project_marker_source_key(path: Path) -> str:
    marker = path / "project.json"
    if not marker.is_file():
        return ""
    try:
        payload = json.loads(marker.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return ""
    return str(payload.get("source_key") or "")


def _write_project_marker(
    project_root: Path,
    *,
    project_name: str,
    project_key: str,
    source_key: str,
) -> None:
    marker = project_root / "project.json"
    payload = {
        "schema_version": "1",
        "project_name": project_name,
        "project_key": project_key,
        "source_key": source_key,
    }
    if marker.is_file():
        current = json.loads(marker.read_text(encoding="utf-8"))
        if current != payload:
            raise ValueError(f"project repository identity changed: {project_root}")
        return
    temporary = marker.with_name(f".{marker.name}.{uuid4().hex}.tmp")
    temporary.write_text(
        json.dumps(payload, ensure_ascii=False, sort_keys=True, indent=2) + "\n",
        encoding="utf-8",
    )
    os.replace(temporary, marker)


def _workflow_key(workflow_name: str, workflow_id: str) -> str:
    readable = _ref_component(workflow_name, fallback="workflow")[:48].strip(".-") or "workflow"
    return f"{readable}-{_short_hash(workflow_id)}"


def _short_key(value: str, *, prefix: str) -> str:
    readable = _path_component(value, fallback=prefix)
    if len(readable) <= 48 and not readable.startswith(("wf_", "rev_", "arch_", "epoch_")):
        return readable
    return f"{prefix}-{_short_hash(value)}"


def _short_hash(value: str) -> str:
    return hashlib.sha256(str(value).encode("utf-8")).hexdigest()[:8]


def _path_component(value: str, *, fallback: str) -> str:
    normalized = _UNSAFE_COMPONENT.sub("-", str(value).strip()).strip(".-")
    return normalized[:80] or fallback


def _ref_component(value: str, *, fallback: str) -> str:
    normalized = _UNSAFE_REF_COMPONENT.sub("-", str(value).strip()).strip(".-")
    normalized = normalized.replace("..", ".")
    if normalized.endswith(".lock"):
        normalized = normalized[:-5] + "-lock"
    return normalized[:80] or fallback
