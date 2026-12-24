"""Portable identity of a Bunshin-owned workspace. External paths are opaque."""
from __future__ import annotations

from pathlib import Path
import re
from typing import Any, Mapping


def _identity(title: str) -> str:
    if title == "__PROACTIVE__":
        return title
    stem = re.sub(r"[^\w-]+", "-", title.casefold()).strip("-")
    if not stem:
        raise ValueError("managed task requires a semantic name")
    return stem


def _path(root: Path, identity: str) -> Path:
    root = root.resolve()
    if identity == "__PROACTIVE__":
        path = root / "proactive"
    else:
        path = root / "data/bunshin/general" / identity
    if path.is_symlink() or path.resolve() != path:
        raise ValueError("managed workspace must be a canonical directory")
    return path


def portable_workspace(workspace: Mapping[str, Any]) -> dict[str, Any]:
    value = dict(workspace)
    if not value.get("managed_git"):
        return value
    # Old task revisions froze the original project name alongside repo_path.
    # It survives title edits and is the authority for the original directory.
    identity = _identity(str(value.get("project_name") or ""))
    if value.get("workspace_id", identity) != identity:
        raise ValueError("managed workspace identity mismatch")
    for alias in ("repo_path", "repo_root", "path", "root"):
        value.pop(alias, None)
    return {**value, "kind": "managed_git", "workspace_id": identity}


def resolve_workspace(root: Path, workspace: Mapping[str, Any]) -> dict[str, Any]:
    value = portable_workspace(workspace)
    if not value.get("managed_git"):
        return value
    return {**value, "kind": "existing_repo", "repo_path": str(_path(root, value["workspace_id"]))}


def managed_workspace(root: Path, workspace: Mapping[str, Any], title: str, family: str) -> dict[str, Any]:
    if workspace.get("kind") != "managed_git" and not workspace.get("managed_git"):
        return dict(workspace)
    if family != "general":
        raise ValueError("managed Git is currently available for general tasks")
    value = resolve_workspace(root, {**workspace, "managed_git": True, "project_name": title})
    if workspace.get("repo_path") and Path(workspace["repo_path"]).resolve() != Path(value["repo_path"]):
        raise ValueError("managed workspace path is derived from the Task title")
    return value


def managed_key(key: str) -> str:
    """Resolve new identity keys and legacy absolute keys for lookup and exclusion."""
    prefix = "managed_git:"
    if key.startswith(prefix):
        identity = key[len(prefix):]
        if _identity(identity) != identity:
            raise ValueError("invalid managed workspace key")
    else:
        old = Path(key)
        if old.name == "proactive" and old.is_absolute():
            identity = "__PROACTIVE__"
        elif old.is_absolute() and old.parent.parts[-3:] == ("data", "bunshin", "general") and _identity(old.name) == old.name:
            identity = old.name
        else:
            raise ValueError("invalid legacy managed workspace key")
    return prefix + identity


def managed_key_path(root: Path, key: str) -> str:
    return str(_path(root, managed_key(key).split(":", 1)[1]))
