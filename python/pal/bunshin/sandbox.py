from __future__ import annotations

import contextlib
import os
import platform
import shlex
import shutil
import site
import sys
import sysconfig
from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import Any

from pal.foundation.log_paths import pal_log_root
from pal.foundation.bwrap_permissions import ReadOnlyBind, append_bind_path, append_dir_scaffold
from pal.foundation.sidecar import python_subprocess_env
from pal.bunshin.ipc import (
    BUNSHIN_RUNTIME_DB_PATH_ENV,
    MODEL_ENTRY_SOCKET_ENV,
    MODEL_POLICY_ORIGIN_ENV,
    ROLE_GATEWAY_TOKEN_ENV,
    ROLE_MODEL_TOKEN_ENV,
)
from pal.bunshin.permissions import (
    BUNSHIN_SANDBOX_REFERENCE_ROOT,
    mount_role_references,
    mount_role_runtime,
    mount_role_runtime_dependencies,
    mount_role_workspace,
)
from pal.bunshin.workspace_tools import _normalized_reference_paths
from pal.shared import BunshinInvocationPack


PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT_ENV = "PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT"
PAL_BUNSHIN_SANDBOX_MIN_FREE_MB_ENV = "PAL_BUNSHIN_SANDBOX_MIN_FREE_MB"
PAL_BUNSHIN_SANDBOX_MAX_RUN_DIRS_ENV = "PAL_BUNSHIN_SANDBOX_MAX_RUN_DIRS"
PAL_BUNSHIN_RUNTIME_ROOT_ENV = "PAL_BUNSHIN_RUNTIME_ROOT"
DEFAULT_BUNSHIN_SANDBOX_MIN_FREE_MB = 256
DEFAULT_BUNSHIN_SANDBOX_MAX_RUN_DIRS = 128

_GIT_CORE_ROOTS = (Path("/usr/lib/git-core"), Path("/usr/libexec/git-core"))

_SECRET_ENV_MARKERS = (
    "API_KEY",
    "TOKEN",
    "SECRET",
    "PASSWORD",
    "CREDENTIAL",
    "PRIVATE_KEY",
    "ACCESS_KEY",
)


@dataclass(frozen=True)
class BunshinSandboxSpec:
    enabled: bool
    backend: str
    runtime_root: Path
    run_id: str
    workspace_path: Path | None = None
    scratch_dir: Path | None = None

    def to_metadata(self) -> dict[str, Any]:
        return {
            "enabled": self.enabled,
            "backend": self.backend,
            "run_id": self.run_id,
            "workspace_path": str(self.workspace_path or ""),
            "scratch_dir": str(self.scratch_dir or ""),
            "network": "isolated",
            "secret_policy": "manager_llm_transport",
        }


@dataclass(frozen=True)
class NativeRoleSandbox:
    """What a native role's launch line needs from outside its own root.

    The root the Manager built is the role's runtime inside, and the resident's
    own installation is bound beside it. The installed language is the one its
    Python tool providers are written in, spelled as their launch line spells
    it.
    """

    root: Path
    binary: Path
    python: Path
    language_paths: tuple[Path, ...]


def sandbox_supported_backend() -> str:
    system = platform.system().lower()
    if system == "linux" and shutil.which("bwrap"):
        return "bwrap"
    return ""


def with_bunshin_sandbox_metadata(runtime_root: Path, pack: BunshinInvocationPack, *, run_id: str) -> BunshinInvocationPack:
    metadata = dict(pack.metadata or {})
    sandbox_config = dict(metadata.get("sandbox") or {})
    if _falsey(sandbox_config.get("enabled")) or _falsey(os.environ.get("PAL_BUNSHIN_SANDBOX")):
        raise RuntimeError("Bunshin execution requires an OS sandbox and cannot be disabled")
    backend = str(sandbox_config.get("backend") or os.environ.get("PAL_BUNSHIN_SANDBOX_BACKEND") or sandbox_supported_backend()).strip()
    if not backend:
        raise RuntimeError("Bunshin execution requires bubblewrap on Linux")
    if backend != "bwrap":
        raise RuntimeError(f"Bunshin execution requires the bubblewrap adapter; unsupported backend: {backend}")
    workspace_path = _workspace_path_from_pack(pack)
    scratch_dir = bunshin_sandbox_scratch_dir(runtime_root, run_id)
    sandbox_metadata = BunshinSandboxSpec(
        enabled=True,
        backend=backend,
        runtime_root=Path(runtime_root),
        run_id=run_id,
        workspace_path=workspace_path,
        scratch_dir=scratch_dir,
    ).to_metadata()
    existing_reference_binds = [
        dict(item or {})
        for item in list(sandbox_config.get("reference_binds") or [])
        if isinstance(item, dict)
    ]
    if existing_reference_binds:
        workspace = _reconcile_projected_reference_paths(
            dict(pack.workspace or {}),
            existing_reference_binds,
        )
        reference_binds = existing_reference_binds
    else:
        workspace, reference_binds = _project_sandbox_references(dict(pack.workspace or {}))
    sandbox_metadata["reference_binds"] = reference_binds
    metadata["sandbox"] = sandbox_metadata
    return BunshinInvocationPack.from_dict(
        {**pack.to_dict(), "workspace": workspace, "metadata": metadata}
    )


def _project_sandbox_references(
    workspace: dict[str, Any],
) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    projected_workspace = dict(workspace or {})
    projected_references: list[dict[str, Any]] = []
    reference_binds: list[dict[str, Any]] = []
    targets: set[str] = set()
    for reference in _normalized_reference_paths(projected_workspace):
        item = dict(reference)
        if bool(item.get("bound_input")):
            projected_references.append(item)
            continue
        name = str(item.get("name") or "reference").strip()
        target = str(BUNSHIN_SANDBOX_REFERENCE_ROOT / _safe_reference_component(name))
        if target in targets:
            raise RuntimeError(f"sandbox reference path collision: {name}")
        targets.add(target)
        bind = {
            "name": name,
            "source_path": str(item.get("path") or ""),
            "target_path": target,
            "include": list(item.get("include") or []),
            "required": bool(item.get("required", True)),
        }
        reference_binds.append(bind)
        item["path"] = _projected_reference_path(bind)
        projected_references.append(item)
    projected_workspace["reference_paths"] = projected_references
    return projected_workspace, reference_binds


def _reconcile_projected_reference_paths(
    workspace: dict[str, Any],
    reference_binds: list[dict[str, Any]],
) -> dict[str, Any]:
    projected = dict(workspace or {})
    binds_by_name = {
        str(item.get("name") or ""): dict(item)
        for item in reference_binds
        if str(item.get("name") or "")
    }
    references: list[dict[str, Any]] = []
    for raw in list(projected.get("reference_paths") or []):
        item = dict(raw or {})
        bind = binds_by_name.get(str(item.get("name") or ""))
        if bind is not None and not bool(item.get("bound_input")):
            item["path"] = _projected_reference_path(bind)
        references.append(item)
    projected["reference_paths"] = references
    return projected


def _projected_reference_path(reference_bind: dict[str, Any]) -> str:
    target = PurePosixPath(str(reference_bind.get("target_path") or ""))
    includes = [
        str(item).replace("\\", "/").strip()
        for item in list(reference_bind.get("include") or [])
        if str(item).strip()
    ]
    if len(includes) == 1 and not any(char in includes[0] for char in "*?["):
        source_file = Path(str(reference_bind.get("source_path") or "")).expanduser() / includes[0]
        if source_file.is_file():
            return str(target.joinpath(*PurePosixPath(includes[0]).parts))
    return str(target)


def _safe_reference_component(value: str) -> str:
    safe = [
        char.lower() if char.isalnum() else char if char in {"-", "_"} else "_"
        for char in str(value or "")
    ]
    return ("".join(safe).strip("_-") or "reference")[:80]


def bunshin_sandbox_scratch_dir(runtime_root: Path, run_id: str) -> Path:
    safe_run_id = _safe_component(run_id or "run")
    temp_root = _preferred_sandbox_scratch_root(runtime_root)
    if _scratch_root_is_usable(temp_root):
        return temp_root / safe_run_id
    return _runtime_sandbox_scratch_root(runtime_root) / safe_run_id


def build_sandboxed_runner_invocation(
    *,
    runtime_root: Path,
    pack: BunshinInvocationPack,
    argv: list[str],
    env: dict[str, str] | None = None,
    role_runtime: bool = True,
    runtime_mounts: tuple[ReadOnlyBind, ...] = (),
    native_role: NativeRoleSandbox | None = None,
) -> tuple[list[str], dict[str, str]]:
    """The launch line of one role attempt under its OS sandbox.

    With ``native_role`` the attempt is a native role: the root the Manager
    built is its runtime inside, the Manager's own runtime is not mounted, and
    the resident's installation and its language are bound as named. The role
    still has its workspace.
    """
    if runtime_mounts and not role_runtime:
        raise ValueError("runtime dependency mounts require a role runtime")
    if native_role is not None and role_runtime:
        raise ValueError("a native role's root is its runtime: the Manager's is not mounted beside it")
    metadata = dict(pack.metadata or {})
    sandbox = dict(metadata.get("sandbox") or {})
    if not bool(sandbox.get("enabled")):
        raise RuntimeError("Bunshin runner invocation is missing its required OS sandbox")
    backend = str(sandbox.get("backend") or "").strip()
    if backend == "bwrap":
        final_env = scrub_bunshin_sandbox_env(
            env or python_subprocess_env(),
            runtime_root=runtime_root,
            run_id=str(sandbox.get("run_id") or ""),
            pack=pack,
            scratch_dir=sandbox.get("scratch_dir"),
        )
        if native_role is not None:
            _carry_native_role_env(final_env, env or {}, role_root=native_role.root)
        return _build_bwrap_invocation(
            runtime_root=runtime_root, pack=pack, sandbox=sandbox, argv=argv,
            env=final_env, role_runtime=role_runtime,
            runtime_mounts=runtime_mounts, native_role=native_role,
        )
    if backend == "docker":
        raise RuntimeError("macOS Docker bunshin sandbox requires PAL_BUNSHIN_DOCKER_IMAGE; the Docker launcher is not wired yet")
    raise RuntimeError(f"unsupported bunshin sandbox backend: {backend or 'unknown'}")


def _coerce_scratch_dir(runtime_root: Path, run_id: str, scratch_dir: str | Path | None) -> Path:
    text = str(scratch_dir or "").strip()
    if text:
        return Path(text).expanduser()
    return bunshin_sandbox_scratch_dir(runtime_root, run_id)


def _preferred_sandbox_scratch_root(runtime_root: Path) -> Path:
    override = str(os.environ.get(PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT_ENV) or "").strip()
    if override:
        return Path(override).expanduser()
    return pal_log_root(runtime_root) / "bunshin" / "sandbox" / "runs"


def _runtime_sandbox_scratch_root(runtime_root: Path) -> Path:
    return Path(runtime_root) / "data" / "bunshin" / "sandbox" / "runs"


def _scratch_root_is_usable(root: Path) -> bool:
    probe = Path(root).expanduser() / f".probe_{os.getpid()}"
    try:
        root.mkdir(parents=True, exist_ok=True)
        probe.mkdir()
        (probe / "write").write_text("ok", encoding="utf-8")
        minimum = _sandbox_min_free_bytes()
        if minimum > 0 and shutil.disk_usage(root).free < minimum:
            return False
        return True
    except OSError:
        return False
    finally:
        with contextlib.suppress(OSError):
            (probe / "write").unlink()
        with contextlib.suppress(OSError):
            probe.rmdir()


def _sandbox_min_free_bytes() -> int:
    return max(0, _env_int(PAL_BUNSHIN_SANDBOX_MIN_FREE_MB_ENV, DEFAULT_BUNSHIN_SANDBOX_MIN_FREE_MB)) * 1024 * 1024


def _sandbox_max_run_dirs() -> int:
    return max(0, _env_int(PAL_BUNSHIN_SANDBOX_MAX_RUN_DIRS_ENV, DEFAULT_BUNSHIN_SANDBOX_MAX_RUN_DIRS))


def _env_int(name: str, default: int) -> int:
    try:
        return int(str(os.environ.get(name) or "").strip() or default)
    except ValueError:
        return default


def scrub_bunshin_sandbox_env(
    env: dict[str, str],
    *,
    runtime_root: Path,
    run_id: str,
    pack: BunshinInvocationPack | None = None,
    scratch_dir: str | Path | None = None,
) -> dict[str, str]:
    result: dict[str, str] = {}
    assignment_token = str(dict(env or {}).get(ROLE_GATEWAY_TOKEN_ENV) or "")
    for key, value in dict(env or {}).items():
        upper = str(key or "").upper()
        if any(marker in upper for marker in _SECRET_ENV_MARKERS):
            continue
        if upper in {"AWS_SESSION_TOKEN", "GOOGLE_APPLICATION_CREDENTIALS"}:
            continue
        result[str(key)] = str(value)
    scratch = _coerce_scratch_dir(runtime_root, run_id, scratch_dir)
    result["PAL_BUNSHIN_SANDBOXED"] = "1"
    result.pop("PAL_BUNSHIN_CONTINUATION_RETRY", None)
    result["PAL_BUNSHIN_WEB_BROKER"] = "1"
    result["PAL_DATABASE_READ_ONLY"] = "1"
    result[PAL_BUNSHIN_RUNTIME_ROOT_ENV] = str(Path(runtime_root).expanduser().resolve())
    if assignment_token:
        result[ROLE_GATEWAY_TOKEN_ENV] = assignment_token
    # bubblewrap mounts the host-side scratch/tmp directory at /tmp. Environment
    # paths must name the sandbox projection, not the now-hidden host path.
    result["HOME"] = "/tmp/home"
    result["TMPDIR"] = "/tmp"
    result["XDG_CACHE_HOME"] = "/tmp/cache"
    result["PYTHONPYCACHEPREFIX"] = "/tmp/pycache"
    result["PYTHONDONTWRITEBYTECODE"] = "1"
    python_user_base = _python_user_base()
    if python_user_base is not None:
        result["PYTHONUSERBASE"] = str(python_user_base)
    python_paths = [str(_pal_source_root()), *_python_dependency_paths()]
    existing_pythonpath = str(result.get("PYTHONPATH") or "").strip()
    if existing_pythonpath:
        python_paths.extend(item for item in existing_pythonpath.split(os.pathsep) if item)
    if python_paths:
        result["PYTHONPATH"] = os.pathsep.join(dict.fromkeys(python_paths))
    if pack is not None:
        _apply_workspace_execution_env(result, pack)
    return result


def _apply_workspace_execution_env(env: dict[str, str], pack: BunshinInvocationPack) -> None:
    workspace = dict(pack.workspace or {})
    manager_bound_names = {
        "PAL_WORKSPACE_ROOT",
        "PAL_BUILD_SCRATCH",
        "PAL_REVIEW_SCRATCH",
    }
    workspace_root = _workspace_path_from_pack(pack)
    if workspace_root is not None:
        env["PAL_WORKSPACE_ROOT"] = str(workspace_root)
    build_scratch = str(workspace.get("build_scratch_dir") or "").strip()
    if build_scratch:
        env["PAL_BUILD_SCRATCH"] = build_scratch
    review_scratch = str(workspace.get("review_scratch_dir") or "").strip()
    if review_scratch:
        env["PAL_REVIEW_SCRATCH"] = review_scratch
    execution_env = dict(workspace.get("execution_env") or {})
    vars_payload = execution_env.get("vars")
    if isinstance(vars_payload, dict):
        for name, value in dict(vars_payload).items():
            key = str(name or "").strip()
            if key in manager_bound_names or not _safe_workspace_env_var_name(key):
                continue
            text = str(value or "").strip()
            if text:
                env[key] = text
    path_prepend = execution_env.get("path_prepend")
    if not isinstance(path_prepend, dict):
        return
    for name, paths in dict(path_prepend).items():
        key = str(name or "").strip()
        if not key or key in manager_bound_names:
            continue
        if isinstance(paths, str):
            raw_paths = [paths]
        elif isinstance(paths, (list, tuple)):
            raw_paths = list(paths)
        else:
            continue
        additions = [str(item).strip() for item in raw_paths if str(item).strip()]
        if not additions:
            continue
        existing = [item for item in str(env.get(key) or "").split(os.pathsep) if item]
        env[key] = os.pathsep.join(dict.fromkeys([*additions, *existing]))


def _safe_workspace_env_var_name(name: str) -> bool:
    if not name:
        return False
    if any(marker in name.upper() for marker in _SECRET_ENV_MARKERS):
        return False
    return all(char.isalnum() or char == "_" for char in name)


def ensure_sandbox_files(
    runtime_root: Path,
    *,
    run_id: str,
    scratch_dir: str | Path | None = None,
) -> tuple[Path, Path]:
    sandbox_root = Path(runtime_root) / "data" / "bunshin" / "sandbox"
    scratch = _coerce_scratch_dir(runtime_root, run_id, scratch_dir)
    shim_dir = sandbox_root / "shim-bin"
    projected_tmp = scratch / "tmp"
    for path in (
        projected_tmp,
        projected_tmp / "home",
        projected_tmp / "cache",
        projected_tmp / "pycache",
        shim_dir,
    ):
        path.mkdir(parents=True, exist_ok=True)
    _prune_sandbox_run_dirs(scratch.parent, keep_run_id=_safe_component(run_id or "run"))
    git_wrapper = shim_dir / "git"
    git_wrapper.write_text(_git_wrapper_text(), encoding="utf-8")
    git_wrapper.chmod(0o755)
    git_internal_wrapper = shim_dir / "git-internal"
    git_internal_wrapper.write_text(_git_internal_wrapper_text(), encoding="utf-8")
    git_internal_wrapper.chmod(0o755)
    return scratch, shim_dir


def _prune_sandbox_run_dirs(root: Path, *, keep_run_id: str) -> None:
    max_dirs = _sandbox_max_run_dirs()
    if max_dirs <= 0:
        return
    try:
        entries = [path for path in Path(root).iterdir() if path.is_dir() and not path.name.startswith(".")]
    except OSError:
        return
    if len(entries) <= max_dirs:
        return

    def sort_key(path: Path) -> tuple[int, float, str]:
        try:
            stat = path.stat()
            mtime = float(stat.st_mtime)
        except OSError:
            mtime = 0.0
        is_current = 1 if path.name == keep_run_id else 0
        return (is_current, mtime, path.name)

    keep: set[Path] = set(sorted(entries, key=sort_key, reverse=True)[:max_dirs])
    for path in entries:
        if path in keep:
            continue
        shutil.rmtree(path, ignore_errors=True)


def _python_sandbox(bwrap: str, tmp_mount: list[str]) -> list[str]:
    args: list[str] = [
        bwrap,
        "--die-with-parent",
        "--unshare-user",
        "--disable-userns",
        "--unshare-pid",
        "--unshare-ipc",
        "--unshare-uts",
        "--unshare-net",
        "--proc",
        "/proc",
        "--dev",
        "/dev",
        *tmp_mount,
    ]
    for link_name, target_name in (("/bin", "usr/bin"), ("/sbin", "usr/sbin"), ("/lib", "usr/lib")):
        if Path(link_name).is_symlink():
            args.extend(["--symlink", target_name, link_name])
    for path in ("/usr", "/etc", "/lib64"):
        host_path = Path(path)
        if host_path.exists():
            args.extend(["--dir", str(host_path)])
            args.extend(["--ro-bind", str(host_path), str(host_path)])
    # The harness runs the resolved current interpreter, which may live outside
    # /usr. Project its code and loaded libpython before narrower binds.
    for python_path in _python_runtime_paths():
        append_bind_path(args, python_path, read_only=True)
    return args


def _carry_native_role_env(target: dict[str, str], source: Mapping[str, str], *, role_root: Path) -> None:
    """What a native role's process needs and the scrub puts aside: the entry's token, the entry's socket, its own root."""
    for name in (ROLE_MODEL_TOKEN_ENV, MODEL_ENTRY_SOCKET_ENV, MODEL_POLICY_ORIGIN_ENV):
        if str(source.get(name) or ""):
            target[name] = str(source[name])
    # When the attempt is bound to the Manager's role gateway, PAL_BUNSHIN_RUNTIME_ROOT
    # stays on the Manager's root so git_shim and draft clients reach role-gateway.sock.
    if not str(target.get(ROLE_GATEWAY_TOKEN_ENV) or "").strip():
        target[PAL_BUNSHIN_RUNTIME_ROOT_ENV] = str(Path(role_root).expanduser().resolve())


def _bind_installed_language(args: list[str], role: NativeRoleSandbox) -> None:
    """Bind a native role's root, the resident's installation, and the language its tool providers are written in.

    The interpreter goes in by its installed name, not its resolved target: a
    virtualenv's launcher finds its own packages through the `pyvenv.cfg`
    beside it. The import roots are bound as the launch line names them, since
    the resident checks each one is a directory before it starts.
    """
    # The root the Manager built is the role's runtime inside: writable, at the path it has outside,
    # so a socket the Manager dials is the socket the resident binds.
    append_bind_path(args, Path(role.root), read_only=False)
    # The resident's own installation: its executable, and the libraries it loads beside it.
    binary = Path(role.binary)
    if not binary.is_absolute() or not binary.is_file():
        raise RuntimeError(f"a sandboxed native role needs an absolute resident executable: {binary}")
    if binary.parent.name == "bin":
        # Installed RUNPATH is $ORIGIN/../lib/pal-native. Binding all of
        # bin would also introduce the venv's python symlink at the exact
        # destination where the launcher must be mounted below.
        libraries = binary.parent.parent / "lib" / "pal-native"
        if binary.is_symlink() or binary.parent.is_symlink() or libraries.parent.is_symlink() or libraries.is_symlink() or not libraries.is_dir():
            raise RuntimeError(f"invalid native role installation under {binary.parent.parent}")
        append_bind_path(args, binary, read_only=True)
        append_bind_path(args, libraries, read_only=True)
    else:
        # Private CMake builds colocate the resident and its images.
        append_bind_path(args, binary.parent, read_only=True)
    python = Path(role.python).absolute()
    if not python.is_file():
        raise RuntimeError(f"a sandboxed native role's language interpreter is unavailable: {python}")
    append_bind_path(args, python, read_only=True)
    configuration = python.parent.parent / "pyvenv.cfg"
    if configuration.is_file():
        append_bind_path(args, configuration, read_only=True)
    if not role.language_paths:
        raise RuntimeError("a sandboxed native role needs the import roots of its language")
    for path in role.language_paths:
        if not Path(path).is_absolute() or not Path(path).is_dir():
            raise RuntimeError(f"a sandboxed native role's import root is not a directory: {path}")
        append_bind_path(args, Path(path), read_only=True)


def _build_bwrap_invocation(
    *,
    runtime_root: Path,
    pack: BunshinInvocationPack,
    sandbox: dict[str, Any],
    argv: list[str],
    env: dict[str, str],
    role_runtime: bool = True,
    runtime_mounts: tuple[ReadOnlyBind, ...] = (),
    native_role: NativeRoleSandbox | None = None,
) -> tuple[list[str], dict[str, str]]:
    bwrap = shutil.which("bwrap")
    if not bwrap:
        raise RuntimeError("bubblewrap is required for Linux bunshin sandboxing")
    run_id = str(sandbox.get("run_id") or (pack.metadata or {}).get("run_id") or "run")
    scratch, shim_dir = ensure_sandbox_files(
        runtime_root,
        run_id=run_id,
        scratch_dir=sandbox.get("scratch_dir"),
    )
    workspace_path = _workspace_path_from_pack(pack)
    if sandbox.get("workspace_path"):
        workspace_path = Path(sandbox["workspace_path"]).expanduser()

    args = _python_sandbox(bwrap, ["--bind", str(scratch / "tmp"), "/tmp"])
    append_dir_scaffold(args, Path(runtime_root))
    if native_role is not None:
        _bind_installed_language(args, native_role)
        run_dir_value = str(pack.workspace.get("run_dir") or "").strip()
        run_dir = Path(run_dir_value).expanduser() if run_dir_value else None
        if run_dir is not None and run_dir.is_dir():
            append_bind_path(args, run_dir, read_only=False)
        if str(env.get(ROLE_GATEWAY_TOKEN_ENV) or "").strip():
            from pal.bunshin.ipc import bunshin_role_socket_path

            endpoint_path = bunshin_role_socket_path(Path(runtime_root).expanduser())
            if not endpoint_path.exists():
                raise RuntimeError("sandboxed Bunshin requires the assignment-scoped Unix role gateway")
            append_bind_path(args, endpoint_path, read_only=True)
    if role_runtime:
        mount_role_runtime(args, Path(runtime_root), pack, env=env)
    source_root = _pal_source_root()
    append_bind_path(args, source_root, read_only=True)
    for python_path in _python_dependency_paths():
        append_bind_path(args, Path(python_path), read_only=True)
    if native_role is None:
        from pal.execution.worker_extensions import worker_dependency_paths
        for dependency_path in worker_dependency_paths(
            Path(runtime_root), env, database_path=env.get(BUNSHIN_RUNTIME_DB_PATH_ENV) or None
        ):
            append_bind_path(args, dependency_path, read_only=True)
    nvm_root = Path.home() / ".nvm"
    if nvm_root.exists():
        append_bind_path(args, nvm_root, read_only=True)
    files = mount_role_workspace(args, workspace_path, pack.workspace)
    if (role_runtime or native_role is not None) and pack.profile_group == "general" and pack.profile_name == "proactive_worker":
        from pal.foundation.proactive_workspace import proactive_workspace_aliases

        if workspace_path is None or not workspace_path.is_dir():
            raise ValueError("scheduled worker requires a mounted worktree")
        owner = Path(runtime_root).absolute()
        # Stored schedules and their scripts can name the pre-sidecar host
        # paths. Project names inside bwrap only, never bind live host data.
        roots = [owner]
        if owner.parts[-2:] == ("sidecars", "bunshin"):
            roots.append(owner.parent.parent)
        roots.append(Path("/tmp/home/.pal"))
        archive = pack.workspace.get("scheduled_archive_snapshot")
        archive_target = owner / "data" / "conversation-history"
        if archive:
            from pal.bunshin.scheduled_inputs import resolve_archive
            runtime_mounts = (*runtime_mounts, ReadOnlyBind(resolve_archive(owner, str(archive)), archive_target))
        for root in dict.fromkeys(roots):
            aliases = proactive_workspace_aliases(root, workspace_path)
            if archive and root != owner:
                aliases += ((root / "data" / "conversation-history", archive_target),)
            for alias, source in aliases:
                append_dir_scaffold(args, alias.parent)
                args.extend(["--symlink", str(source), str(alias)])

    reference_binds = [
        dict(item or {})
        for item in list(sandbox.get("reference_binds") or [])
        if isinstance(item, dict)
    ]
    if not reference_binds:
        _, reference_binds = _project_sandbox_references(dict(pack.workspace or {}))
    mount_role_references(args, reference_binds)
    _append_git_shim_binds(args, shim_dir)
    if runtime_mounts:
        mount_role_runtime_dependencies(args, runtime_root, scratch / "tmp", runtime_mounts)
    args.extend(["--chdir", _sandbox_cwd(pack), "--"])
    args.extend(argv)
    if (role_runtime or native_role is not None) and files:
        from pal.execution.mounted_file_editor import with_mounted_file_editor

        editor = _python_sandbox(bwrap, ["--tmpfs", "/tmp"])
        return with_mounted_file_editor(
            args, editor, env, files=files,
            python_paths=[str(source_root), *_python_dependency_paths()], shadow_root=Path("/tmp/pal/bunshin"),
        )
    return args, env


def _command_targets(command: str) -> tuple[Path, ...]:
    return tuple(
        Path(prefix) / command
        for prefix in ("/usr/bin", "/bin", "/usr/local/bin", "/usr/sbin", "/sbin")
    )


def _git_entrypoint_targets() -> tuple[Path, ...]:
    candidates = [*_command_targets("git")]
    for root in _GIT_CORE_ROOTS:
        candidate = root / "git"
        if candidate.exists() or candidate.is_symlink():
            candidates.append(candidate)
    return tuple(dict.fromkeys(candidates))


def _git_internal_targets() -> tuple[Path, ...]:
    targets: list[Path] = []
    for root in _GIT_CORE_ROOTS:
        if not root.is_dir():
            continue
        # Guard lexical helper names even for broken/cyclic symlinks: their
        # targets can become executable after the gateway mounts are applied.
        targets.extend(
            path
            for path in root.glob("git-*")
            if path.is_symlink() or (path.is_file() and os.access(path, os.X_OK))
        )
    return tuple(dict.fromkeys(targets))


def _append_git_shim_binds(args: list[str], shim_dir: Path) -> None:
    # Resolve directory aliases (for example /bin -> /usr/bin), but NEVER
    # resolve the final component: git-add -> git still needs the hard block,
    # while git itself must retain the classified read-only gateway.
    guards: dict[Path, Path] = {}
    for target in _git_entrypoint_targets():
        if target.exists() or target.is_symlink():
            guards[target.parent.resolve() / target.name] = shim_dir / "git"
    for target in _git_internal_targets():
        guards[target.parent.resolve() / target.name] = shim_dir / "git-internal"

    projected = {target.parent for target in guards if target.is_symlink()}
    # Reconstruct only directories already exposed by a same-path read-only
    # bind. In particular, a git-core directory alias must not import siblings
    # from a previously hidden host directory, or cover earlier nested mounts.
    exposed_roots: list[Path] = []
    previous_mounts: list[Path] = []
    redirected_mounts: list[Path] = []
    for index, argument in enumerate(args):
        if argument in {"--bind", "--ro-bind"}:
            source, destination = args[index + 1:index + 3]
            mounted_path = Path(destination).resolve()
            previous_mounts.append(mounted_path)
            if source != destination:
                redirected_mounts.append(mounted_path)
            if argument == "--ro-bind" and source == destination and Path(source).is_dir():
                exposed_roots.append(mounted_path)
        elif argument in {"--tmpfs", "--remount-ro", "--proc", "--dev"}:
            mounted_path = Path(args[index + 1]).resolve()
            previous_mounts.append(mounted_path)
            if argument != "--remount-ro":
                redirected_mounts.append(mounted_path)
    for directory in projected:
        if not any(directory != root and directory.is_relative_to(root) for root in exposed_roots):
            raise RuntimeError(f"Git shim projection is outside an existing read-only mount: {directory}")
        if any(directory.is_relative_to(mount) for mount in redirected_mounts):
            raise RuntimeError(f"Git shim projection is hidden by an existing mount: {directory}")
        if any(mount.is_relative_to(directory) for mount in previous_mounts):
            raise RuntimeError(f"Git shim projection would replace an existing mount: {directory}")
    for directory in sorted(projected, key=lambda path: (len(path.parts), str(path))):
        # bwrap refuses a bind over a symlink in the read-only /usr mount.
        # A private directory projection provides real mount points for guarded
        # names without modifying the host, following arbitrary helper targets,
        # or making the system directory writable inside the sandbox.
        args.extend(["--tmpfs", str(directory)])
        for entry in sorted(directory.iterdir()):
            wrapper = guards.get(entry)
            if wrapper is not None:
                args.extend(["--ro-bind", str(wrapper), str(entry)])
            elif entry.is_symlink():
                args.extend(["--symlink", os.readlink(entry), str(entry)])
            else:
                args.extend(["--ro-bind", str(entry), str(entry)])
        args.extend(["--remount-ro", str(directory)])
    for target, wrapper in guards.items():
        if target.parent not in projected:
            args.extend(["--ro-bind", str(wrapper), str(target)])


def _sandbox_cwd(pack: BunshinInvocationPack) -> str:
    path = _workspace_path_from_pack(pack)
    return str(path) if path else "/tmp"


def _workspace_path_from_pack(pack: BunshinInvocationPack) -> Path | None:
    workspace = dict(pack.workspace or {})
    for key in ("repo_path", "task_repo_path", "target_repo_path", "run_dir"):
        value = str(workspace.get(key) or "").strip()
        if value:
            return Path(value).expanduser()
    return None


def _safe_component(value: str) -> str:
    safe = [char if char.isalnum() or char in {"-", "_", "."} else "_" for char in str(value or "")]
    return ("".join(safe).strip("._") or "run")[:120]


def _python_runtime_paths() -> tuple[Path, ...]:
    """Expose Python's executable, standard library and loaded shared library.

    The harness resolves sys.executable, so virtualenv executable aliases do not
    need additional mounts. Use the base interpreter's installed paths rather
    than build-time LIBDIR/DESTSHARED (which can be stale after relocation).
    """
    executable = Path(sys.executable)
    if not executable.is_absolute():
        raise RuntimeError("sandbox Python executable must be an absolute path")
    executable = executable.resolve(strict=True)
    if not executable.is_file() or not os.access(executable, os.X_OK):
        raise RuntimeError(f"sandbox Python executable is unavailable: {executable}")
    installed = sysconfig.get_paths(vars={
        "base": sys.base_prefix,
        "platbase": sys.base_exec_prefix,
    })
    expected_name = f"python{sys.version_info.major}.{sys.version_info.minor}"
    libraries: list[Path] = []
    for key in ("stdlib", "platstdlib"):
        value = str(installed.get(key) or "")
        path = Path(value)
        # Fail closed on missing paths or unexpected broad roots. In particular
        # never turn an incomplete Python installation into a /opt/prefix bind.
        if not value or not path.is_absolute():
            raise RuntimeError(f"sandbox Python {key} path is invalid: {value}")
        path = path.resolve(strict=True)
        if not path.is_dir() or path.name != expected_name:
            raise RuntimeError(f"sandbox Python {key} is not a versioned library directory: {path}")
        libraries.append(path)
    if not (libraries[0] / "encodings" / "__init__.py").is_file():
        raise RuntimeError(f"sandbox Python standard library is incomplete: {libraries[0]}")
    return tuple(dict.fromkeys([*libraries, executable, *_python_shared_library_paths()]))


def _python_shared_library_paths() -> tuple[Path, ...]:
    """Find the actual loaded libpython after relocation, without binding LIBDIR."""
    if sys.platform != "linux":
        return ()
    library_name = f"libpython{sys.version_info.major}.{sys.version_info.minor}{sys.abiflags}.so"
    paths: list[Path] = []
    # Build-time LIBDIR can point at a different installation. Linux's mappings
    # identify the runtime file, including its SONAME version. Keep file mounts
    # narrow: neighboring prefix files are not part of the worker's authority.
    for line in Path("/proc/self/maps").read_text(encoding="utf-8", errors="surrogateescape").splitlines():
        fields = line.split(maxsplit=5)
        if len(fields) != 6:
            continue
        path = Path(fields[5])
        if path.name != library_name and not path.name.startswith(library_name + "."):
            continue
        if not path.is_absolute():
            raise RuntimeError(f"sandbox Python shared library path is invalid: {path}")
        path = path.resolve(strict=True)
        if not path.is_file():
            raise RuntimeError(f"sandbox Python shared library is unavailable: {path}")
        paths.append(path)
    return tuple(dict.fromkeys(paths))


def _python_dependency_paths() -> list[str]:
    candidates: list[str] = []
    for key in ("purelib", "platlib"):
        value = sysconfig.get_paths().get(key)
        if value:
            candidates.append(value)
    with contextlib.suppress(Exception):
        candidates.append(site.getusersitepackages())
    for value in sys.path:
        text = str(value or "").strip()
        if "site-packages" in text or "dist-packages" in text:
            candidates.append(text)
    paths: list[str] = []
    for value in candidates:
        path = Path(value).expanduser()
        if not path.is_absolute() or not path.exists() or not path.is_dir():
            continue
        paths.append(str(path))
    return list(dict.fromkeys(paths))


def _python_user_base() -> Path | None:
    with contextlib.suppress(Exception):
        value = site.getuserbase()
        path = Path(value).expanduser()
        if path.is_absolute():
            return path
    return None


def _pal_source_root() -> Path:
    return Path(__file__).resolve().parents[2]


def _falsey(value: Any) -> bool:
    return str(value or "").strip().lower() in {"0", "false", "no", "off", "disabled"}


def _git_wrapper_text() -> str:
    shim = shlex.quote(str(Path(__file__).with_name("git_shim.py")))
    return (
        "#!/bin/sh\n"
        f"exec /usr/bin/python3 {shim} \"$@\"\n"
    )


def _git_internal_wrapper_text() -> str:
    return (
        "#!/bin/sh\n"
        "echo \"blocked internal Git entry point. Run a classified read-only git subcommand through run_shell.\" >&2\n"
        "exit 126\n"
    )
