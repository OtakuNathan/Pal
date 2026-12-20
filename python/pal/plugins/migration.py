"""Build a new offline runtime from a stopped snapshot, in either direction.

This command never starts a service or imports a plugin from the snapshot.
The caller selects the installed binaries and extension versions separately.
"""
from __future__ import annotations

import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import re
import shutil
import sqlite3
import stat
import tempfile
import tomllib

from pal.bunshin.checkpoint import open_agent_session_checkpoint, seal_agent_session_checkpoint
from pal.bunshin.cutover import require_bunshin_runtime_stopped
from pal.packages.process import runtime_lease
from pal.plugins.shell_migration import SHELL_TREES, transfer_shell
from pal.plugins.layout import FIRST_PARTY, PROTOCOL, installed_root, roster
from pal.plugins.private_state import _check, _flush, _reader, rollback_copy, split


_CONFIG = Path("config/native_tool_providers.json")
_INBOX = "data/background-inbox.sqlite3"
_ACTIVATION = {
    "pal.plugins.native_tools": "management",
    "pal.execution.native_tools": "execution",
    "pal.plugins_builtin.memory.native_tools": "memory",
    "pal.plugins_builtin.memory.native_mutations": "memory_writes",
}
# Only owner-specific trees are transferred. No link to the resident's database,
# key, configuration directory or model credential store is created.
_TREES = (
    ("skill", "SKILL", "SKILL"),
    ("artifact", "artifacts", "artifacts"),
    ("mcp", "plugins/mcp", "plugins/mcp"),
    ("lsp", "plugins/lsp", "plugins/lsp"),
    ("mcp", "data/mcp", "data/mcp"),
    ("lsp", "data/lsp", "data/lsp"),
    ("web_fetch", "data/web_fetch", "data/web_fetch"),
    ("channel.android_companion", "data/android_companion", "data/android_companion"),
    ("channel.desktop_avatar", "data/desktop_avatar", "data/desktop_avatar"),
    ("android_browser", "data/android_browser", "data/android_browser"),
    ("st7789_face", "data/face_sidecar", "data/face_sidecar"),
    ("oled_status", "data/oled_status", "data/oled_status"),
    *SHELL_TREES,
    ("bunshin", "proactive", "proactive"),
    ("bunshin", "data/bunshin", "data/bunshin"),
    ("bunshin", "data/bunshin/runtime/role-roots", "roles"),
    (".inbox", _INBOX, "background-inbox.sqlite3"),
)


def convert_providers(old: dict, names: dict[str, str] | None = None) -> dict:
    """Translate exact installed names. Never guess a package by importing it."""
    if (type(old) is not dict or set(old) - {"modules", "isolated_modules", "expose_discovery_builtins", "observation_plugins", "role_models"}
            or old.get("expose_discovery_builtins", True) is not True):
        raise ValueError("Unsupported legacy provider settings. Supply an explicit host plan")
    modules: set[str] = set()
    actions = {}
    providers: dict[str, dict] = {}
    bindings = {f"pal.plugins_builtin.{key}.native_tools": key for key in (*FIRST_PARTY, "android_pairing")}
    bindings["pal_shell_native.native_tools"] = "remote"
    for name in ("android_browser", "desktop_avatar_emotion"):
        bindings[f"pal.community.{name}.native_tools"] = name
    for entry, name in (names or {}).items():
        if entry in bindings or entry in _ACTIVATION or not re.fullmatch(r"[a-z][a-z0-9_]{0,95}", name):
            raise ValueError("Invalid explicit plugin binding")
        bindings[entry] = name
    for group in ("modules", "isolated_modules"):
        values = old.get(group, [])
        if not isinstance(values, list):
            raise ValueError(f"{group} must be a list")
        for entry in values:
            if type(entry) is not str or entry in modules:
                raise ValueError("Invalid or duplicate module name")
            modules.add(entry)
            if entry in _ACTIVATION and group == "modules":
                actions[_ACTIVATION[entry]] = True
            elif entry in bindings and bindings[entry] not in providers:
                providers[bindings[entry]] = {}
            else:
                raise ValueError(f"No unique sidecar assignment for {entry}")
    if "remote" in providers:
        if actions.get("execution"):
            raise ValueError("Conflicting legacy execution providers")
        actions["execution"] = True
    observers = old.get("observation_plugins", {})
    if type(observers) is not dict:
        raise ValueError("Invalid observer bindings")
    supported = {"st7789_face": "st7789_face_runtime", "oled_status": "oled_status_runtime"}
    for name, source in observers.items():
        if name in providers or name not in supported or source != supported[name]:
            raise ValueError(f"Observer {name} needs a reviewed sidecar binding")
        providers[name] = {}
    plan = roster(providers, **actions)
    if "role_models" in old:
        plan["role_models"] = old["role_models"]
        _validate_role_grant(plan)
    return plan


def _validate_role_grant(plan: dict) -> None:
    grant = plan["role_models"]
    if (not isinstance(grant, dict) or "bunshin" not in plan["providers"] or set(grant) - {"endpoints", "environment"}
            or not grant.get("endpoints")):
        raise ValueError("Invalid role model grant")
    for key in ("endpoints", "environment"):
        values = grant.get(key, [])
        if (not isinstance(values, list) or len(values) > 64
                or any(type(item) is not str or not item or len(item.encode()) > 192
                       or any(ch in item for ch in "=\0\n\r") for item in values)
                or len(set(values)) != len(values)):
            raise ValueError("Invalid role model selection")


def _role_access(root: Path, plan: dict) -> dict:
    """Check explicit access against the copied catalogue without reading credentials."""
    if "role_models" not in plan:
        if "bunshin" in plan["providers"]:
            return {"status": "not_granted", "count": 0,
                    "advice": "Role model access is disabled. To grant it, supply role_models in a reviewed --host-plan."}
        return {"status": "unrequested", "count": 0}
    _validate_role_grant(plan)
    grant = plan["role_models"]
    with closing(_reader(root / "pal.sqlite3")) as db:
        references = set()
        for name in grant["endpoints"]:
            rows = db.execute("""SELECT credential_ref FROM llm_endpoints WHERE enabled=1 AND endpoint_id=?
                               AND transport='http' AND auth_kind IN ('api_key_ref','local_provider_auth')""",
                              (name,)).fetchall()
            if len(rows) != 1:
                raise ValueError("Role grant must select an enabled HTTP endpoint")
            references.add(rows[0][0])
        if not references.issuperset(grant.get("environment", ())):
            raise ValueError("Role environment grant is unrelated to the selected endpoints")
    return {"status": "configured", "count": len(grant["endpoints"])}


def _strict_object(pairs):
    value = dict(pairs)
    if len(value) != len(pairs):
        raise ValueError("Duplicate host configuration key")
    return value


def _copy_entry(source: Path, destination: Path, excluded: set[Path], anchor: Path) -> None:
    if source in excluded:
        return
    info = source.lstat()
    if stat.S_ISLNK(info.st_mode):
        relative = os.readlink(source)
        if os.path.isabs(relative) or not source.resolve(strict=True).is_relative_to(anchor):
            raise ValueError(f"External link requires an explicit rebind: {source.name}")
        destination.symlink_to(relative)
        return
    if stat.S_ISDIR(info.st_mode):
        destination.mkdir(mode=0o700, exist_ok=True)
        for child in source.iterdir():
            if child.name in ("__pycache__", ".runtime.lock", ".bunshin-lifecycle.lock"):
                continue
            if child.name.endswith(("-wal", "-shm", "-journal")):
                leader = child.with_name(child.name.rsplit("-", 1)[0])
                if leader.is_file() and not leader.is_symlink():
                    with leader.open("rb") as f:
                        if f.read(16) == b"SQLite format 3\0":
                            continue
            _copy_entry(child, destination / child.name, excluded, anchor)
        _flush(destination)
        return
    if not stat.S_ISREG(info.st_mode):
        raise ValueError(f"Expected a stopped snapshot with regular files: {source.name}")
    with source.open("rb") as f:
        sqlite = f.read(16) == b"SQLite format 3\0"
    if sqlite:
        with closing(_reader(source)) as db, closing(sqlite3.connect(destination)) as target:
            db.backup(target)
            _check(target)
        destination.chmod(0o600)
    else:
        shutil.copy2(source, destination)
        destination.chmod(0o400 | (info.st_mode & 0o300))
    with destination.open("rb") as fd:
        os.fsync(fd.fileno())


def _reseal_roles(source: Path, destination: Path) -> int:
    """Transfer the selected head and file projections with the destination key."""
    count = 0
    def reseal(raw: str, identity: str) -> str:
        nonlocal count
        opened = open_agent_session_checkpoint(source, json.loads(raw), read_only=True)
        if opened["logical_coroutine_id"] != identity:
            raise ValueError("Checkpoint belongs to another role session")
        updated = seal_agent_session_checkpoint(destination, opened)
        if open_agent_session_checkpoint(destination, updated, read_only=True) != opened:
            raise ValueError("Role checkpoint changed during cutover")
        count += 1
        return json.dumps(updated, ensure_ascii=False, sort_keys=True, allow_nan=False)

    data = destination / "data/bunshin"
    if not data.exists():
        return 0
    path = data / "bunshin.sqlite3"
    if path.is_file():
        with closing(sqlite3.connect(path)) as db, db:
            db.execute("PRAGMA trusted_schema=OFF")
            for table in ("bunshin_role_checkpoint_heads", "bunshin_v2_role_checkpoint_heads"):
                if not db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", (table,)).fetchone():
                    continue
                for session, raw in db.execute(f"SELECT session_id,envelope_json FROM {table}").fetchall():
                    db.execute(f"UPDATE {table} SET envelope_json=? WHERE session_id=?", (reseal(raw, session), session))
            _check(db)
    for current in (data / "checkpoints").glob("*/current.json"):
        if current.is_symlink() or current.parent.is_symlink():
            raise ValueError("Invalid checkpoint link")
        current.write_text(reseal(current.read_text(), current.parent.name))
    return count


def _move_artifacts(database: Path, source: Path, destination: Path) -> int:
    old = str(source / "artifacts") + os.sep
    new = str(destination / "artifacts") + os.sep
    count = 0
    with closing(sqlite3.connect(database)) as db, db:
        db.execute("PRAGMA trusted_schema=OFF")
        for table, field in (("artifact_records", "original_path"), ("artifact_records", "normalized_path"),
                             ("artifact_representations", "path")):
            count += db.execute(
                f"UPDATE {table} SET {field}=? || substr({field},?) WHERE substr({field},1,?)=?",
                (new, len(old) + 1, len(old), old),
            ).rowcount
        _check(db)
    return count


def _socket(database: Path, source: Path, destination: Path) -> None:
    with closing(sqlite3.connect(database)) as db, db:
        db.execute("PRAGMA trusted_schema=OFF")
        if not db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='channel_endpoints'").fetchone():
            return
        for name, binding in db.execute("SELECT endpoint_id,binding_key FROM channel_endpoints WHERE channel_kind='socket'").fetchall():
            path = Path(binding)
            if path.is_absolute():
                if not path.is_relative_to(source) or ".." in path.parts:
                    raise ValueError("External socket requires an explicit rebind")
                db.execute("UPDATE channel_endpoints SET binding_key=? WHERE endpoint_id=?",
                           (str(destination / path.relative_to(source)), name))


def _channel_trees(root: Path, reverse: bool) -> tuple[tuple[str, str, str], ...]:
    """Resolve only declared endpoint roots, without importing channel code."""
    providers = {}
    for manifest in sorted((root / "channel/providers").glob("*/provider.toml")):
        if manifest.resolve(strict=True) != manifest:
            raise ValueError("Unexpected provider manifest link")
        with manifest.open("rb") as stream:
            provider = tomllib.load(stream)
        name = manifest.parent.name
        if provider.get("provider_id") != name or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_.-]{0,95}", name):
            raise ValueError("Invalid provider identity")
        types = provider.get("native_physical", {}).get("endpoint_types", [name])
        if not isinstance(types, list) or not all(isinstance(k, str) and k for k in types):
            raise ValueError("Invalid endpoint types")
        for kind in types:
            if providers.setdefault(kind, name) != name:
                raise ValueError("Ambiguous endpoint ownership")
    paths: dict[str, str] = {}
    with closing(_reader(root / "pal.sqlite3")) as db:
        if db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='channel_endpoints'").fetchone():
            for endpoint, kind in db.execute("SELECT endpoint_id,channel_kind FROM channel_endpoints"):
                if kind == "socket":
                    continue
                name = providers.get(kind, kind)
                if (not isinstance(name, str) or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_.-]{0,95}", name)
                        or not isinstance(endpoint, str) or not endpoint or Path(endpoint).name != endpoint
                        or endpoint in (".", "..") or "\0" in endpoint or endpoint in paths):
                    raise ValueError("Invalid or duplicate channel state address")
                paths[endpoint] = "channel." + name
    if reverse:
        # Retired endpoints can still own pairing and response journals.
        for folder in (root / "sidecars").glob("channel.*/data/channel"):
            owner = folder.parent.parent.name
            if folder.resolve() != folder or not re.fullmatch(r"channel\.[A-Za-z][A-Za-z0-9_.-]{0,95}", owner):
                raise ValueError("Invalid channel state owner")
            for entry in folder.iterdir():
                if paths.setdefault(entry.name, owner) != owner:
                    raise ValueError("Conflicting channel state owners")
    return tuple((owner, f"data/channel/{key}", f"data/channel/{key}") for key, owner in paths.items())


def _copy_owned(source: Path, destination: Path, reverse: bool, trees: tuple) -> None:
    for name, old, new in trees:
        src = source / ("sidecars/" + name + "/" + new if reverse else old)
        dest = destination / (old if reverse else "sidecars/" + name + "/" + new)
        if not os.path.lexists(src):
            continue
        if src.is_symlink() or src.resolve() != src:
            raise ValueError(f"Unexpected owner link at {src.name}")
        private = source / "sidecars" / name if reverse else source
        if reverse and not src.is_relative_to(private):
            raise ValueError("Invalid private state address")
        parent = destination
        for part in dest.parent.relative_to(destination).parts:
            parent = parent / part
            if not os.path.lexists(parent):
                parent.mkdir(mode=0o700)
            if parent.is_symlink() or not parent.is_dir():
                raise ValueError("Unsafe state destination parent")
        if os.path.lexists(dest):
            raise ValueError(f"Private state destination conflict at {dest.name}")
        _copy_entry(src, dest, {source / "data/bunshin/runtime/role-roots"} if not reverse and old == "data/bunshin" else set(), src)


def migrate_copy(source: Path, destination: Path, *, reverse: bool = False, host_plan: dict | None = None) -> dict:
    """Publish to a fresh sibling. Activation and installer ownership stay outside this command."""
    source = source.resolve(strict=True)
    destination = destination.parent.resolve(strict=True) / destination.name
    if destination.is_relative_to(source) or os.path.lexists(destination) or not (source / "pal.sqlite3").is_file():
        raise ValueError("Choose an existing offline source and a fresh destination outside it")
    if reverse and host_plan is not None:
        raise ValueError("A rollback uses its exact predecessor host plan")
    with runtime_lease(source), tempfile.TemporaryDirectory(dir=destination.parent, prefix=".private-") as tmp:
        stage = Path(tmp) / "root"
        role = installed_root(source, "bunshin")
        require_bunshin_runtime_stopped(role)
        original = source / _CONFIG
        previous = source / "sidecars/previous-providers.json"
        if original.resolve() != original or (reverse and previous.resolve() != previous):
            raise ValueError("Host configuration cannot be a link")
        old = original.read_bytes()
        if reverse:
            if role == source or not previous.is_file():
                raise ValueError("No reversible predecessor")
            plan = previous.read_bytes()
        else:
            if os.path.lexists(source / "sidecars"):
                raise ValueError("Already split. Do not replace current plugin storage")
            configured = host_plan if host_plan is not None else convert_providers(json.loads(old, object_pairs_hook=_strict_object))
            if not isinstance(configured, dict) or configured.get("protocol") != PROTOCOL or not isinstance(configured.get("providers"), dict):
                raise ValueError("Invalid host plan")
            plan = json.dumps(configured, ensure_ascii=False, indent=2, allow_nan=False).encode()
        trees = _TREES + _channel_trees(source, reverse)
        excluded = {source / old_path for _, old_path, _ in trees}
        excluded.update((source / "sidecars", original))
        if reverse:
            excluded.add(source / "pal.sqlite3")
        _copy_entry(source, stage, excluded, source)
        if reverse:
            rollback_copy(source, stage / "pal.sqlite3")
        else:
            split(stage)
            (stage / "sidecars/previous-providers.json").write_bytes(old)
        role_access = {"status": "predecessor"} if reverse else _role_access(stage, configured)
        _copy_owned(source, stage, reverse, trees)
        (stage / _CONFIG).write_bytes(plan)
        _socket(stage / "pal.sqlite3", source, destination)
        relative = Path() if reverse else Path("sidecars/bunshin")
        checkpoints = _reseal_roles(role, stage / relative)
        shell = source / "sidecars/remote" if reverse else source
        shell_relative = Path() if reverse else Path("sidecars/remote")
        shell_checkpoints = transfer_shell(shell, stage / shell_relative, destination / shell_relative)
        before = source / "sidecars/artifact" if reverse else source
        after = Path() if reverse else Path("sidecars/artifact")
        paths = _move_artifacts(stage / after / "pal.sqlite3", before, destination / after)
        for file in (_CONFIG, "pal.sqlite3"):
            with (stage / file).open("rb") as fd:
                os.fsync(fd.fileno())
        _flush(stage)
        if os.path.lexists(destination):
            raise FileExistsError(destination)
        stage.rename(destination)
        _flush(destination.parent)
        return {"operation": "restore" if reverse else "split", "role_checkpoints": checkpoints,
                "shell_checkpoints": shell_checkpoints, "artifact_paths": paths,
                "destination": str(destination), "role_model_access": role_access}


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("--runtime-root", required=True, type=Path)
    arguments.add_argument("--candidate-root", required=True, type=Path)
    arguments.add_argument("--rollback", action="store_true")
    arguments.add_argument("--host-plan", type=Path)
    options = arguments.parse_args()
    plan = json.loads(options.host_plan.read_text(), object_pairs_hook=_strict_object) if options.host_plan else None
    print(json.dumps(migrate_copy(options.runtime_root, options.candidate_root, reverse=options.rollback, host_plan=plan)))


if __name__ == "__main__":
    main()
