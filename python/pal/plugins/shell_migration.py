"""Offline transfer of the Shell plugin's durable state. No plugin code is run."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import sys
import tomllib

from pal.foundation.encryption import EncryptedJsonEnvelopeCodec


# Only state owned by this plugin. A running worker, its sockets, session
# processes and the host master key are never part of this transfer.
_TREES = (
    "config/remote.toml",
    "config/local-worker.toml",
    "remote",
    "data/local-shell/next-id",
    "data/remote-capabilities",
    "data/remote/files.v1",
)
SHELL_TREES = tuple(("remote", entry, entry) for entry in _TREES)
_PURPOSE = "pal.remote.files.v1"
_PATH_ASSIGNMENT = re.compile(
    r"""(?m)^([ \t]*(client_key|known_hosts|ssh_identity|socket_path)[ \t]*=[ \t]*)"""
    r"""("(?:\\.|[^"\\\r\n])*"|'[^'\r\n]*')(?=[ \t]*(?:#.*)?$)"""
)


def _replace(path: Path, payload: str) -> None:
    path.chmod(0o600)
    with path.open("w", encoding="utf-8") as f:
        f.write(payload)
        f.flush()
        os.fsync(f.fileno())


def _reseal(source: Path, staged: Path) -> int:
    current = staged / "data/remote/files.v1"
    if not current.exists():
        return 0
    for root in (source, staged):
        key = root / "data/security/runtime_state.key"
        if key.resolve() != key:
            raise ValueError("Unexpected Shell checkpoint key link")
    reader = EncryptedJsonEnvelopeCodec(source, _PURPOSE, read_only=True)
    evidence = reader.decrypt(current.read_text(encoding="ascii"))
    if (set(evidence) != {"scopes", "calls"} or not isinstance(evidence["scopes"], dict)
            or not isinstance(evidence["calls"], dict)):
        raise ValueError("Unknown Shell file evidence format")
    for row in evidence["scopes"].values():
        if (not isinstance(row, dict) or row.get("live") != {} or row.get("pending") != []
                or row.get("unresolved") != {}):
            raise ValueError("Reconcile retained Shell file work before moving its owner")
        if (type(row.get("target")) is not int or row["target"] < 1 or type(row.get("closed")) is not bool
                or type(row.get("revision")) is not int or row["revision"] < 0
                or not all(isinstance(row.get(k), str) and row[k]
                           for k in ("scope", "epoch", "binding", "worker_id", "lifetime"))
                or (row.get("visible") is not None and (not isinstance(row["visible"], list)
                    or not all(isinstance(item, str) and item for item in row["visible"])))):
            raise ValueError("Invalid Shell file scope")
    for call in evidence["calls"].values():
        if (not isinstance(call, dict) or not isinstance(call.get("key"), str)
                or call["key"] not in evidence["scopes"]):
            raise ValueError("Missing owner for a Shell file call")
    writer = EncryptedJsonEnvelopeCodec(staged, _PURPOSE)
    _replace(current, writer.encrypt(evidence))
    if writer.decrypt(current.read_text(encoding="ascii")) != evidence:
        raise ValueError("Shell file evidence verification failed")
    return 1


def _rebind(config: Path, source: Path, staged: Path, destination: Path, *, local: bool) -> None:
    """Change only reviewed path assignments, then compare the entire TOML value."""
    if not config.is_file():
        return
    raw = config.read_text(encoding="utf-8")
    model = tomllib.loads(raw)
    changes: dict[tuple[str, str], str] = {}
    if local:
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

        client = model.get("client_id")
        if not isinstance(client, str) or not re.fullmatch(r"[A-Za-z0-9_.-]+", client):
            raise ValueError("Invalid local Shell worker client")
        key = staged / "remote" / f"{client}-remote.key"
        if key.resolve() != key or not key.is_file():
            raise ValueError("Missing local Shell worker identity")
        secret = Ed25519PrivateKey.from_private_bytes(bytes.fromhex(key.read_text(encoding="ascii").strip()))
        if secret.public_key().public_bytes_raw().hex() != str(model.get("client_public_key")).lower():
            raise ValueError("Local Shell worker identity does not match its configuration")
        key.chmod(0o600)
        old = model.get("socket_path")
        if not isinstance(old, str) or Path(old) != source / "data/local-worker/worker.sock":
            raise ValueError("Local Shell worker socket needs an explicit rebind")
        new = str(destination / "data/local-worker/worker.sock")
        if len(os.fsencode(new)) >= (104 if sys.platform == "darwin" else 108) or any(c in new for c in ":\n"):
            raise ValueError("Use a shorter, socket-safe destination for the local Shell worker")
        directory = staged / "data/local-worker"
        if directory.resolve() != directory:
            raise ValueError("Unexpected local Shell worker directory link")
        directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        changes["socket_path", old] = model["socket_path"] = new
    else:
        targets = model.get("targets", [])
        if not isinstance(targets, list) or not all(isinstance(row, dict) for row in targets):
            raise ValueError("Invalid Shell target configuration")
        for row in targets:
            # A remote socket belongs to another machine. Never change it or
            # follow external configuration, credentials or host paths.
            for name in ("client_key", "known_hosts", "ssh_identity"):
                if name not in row:
                    continue
                old = row[name]
                if not isinstance(old, str) or ".." in Path(old).parts:
                    raise ValueError("Invalid Shell client path")
                path = Path(old)
                if not path.is_relative_to(source):
                    continue
                if not path.is_relative_to(source / "remote"):
                    raise ValueError("Shell client file requires an explicit rebind")
                rel = path.relative_to(source)
                copy = staged / rel
                if copy.resolve() != copy or not copy.is_file():
                    raise ValueError("Missing local Shell client file")
                copy.chmod(0o600)
                changes[name, old] = row[name] = str(destination / rel)
    if changes:
        def update(match: re.Match[str]) -> str:
            old = tomllib.loads("v=" + match[3])["v"]
            value = changes.get((match[2], old))
            return match[0] if value is None else match[1] + json.dumps(value, ensure_ascii=False)

        edited = _PATH_ASSIGNMENT.sub(update, raw)
        if tomllib.loads(edited) != model:
            raise ValueError("Shell TOML paths need an explicit rebind")
        _replace(config, edited)


def transfer_shell(source: Path, staged: Path, destination: Path) -> int:
    for name in ("local-worker.toml", "remote.toml"):
        _rebind(staged / "config" / name, source, staged, destination, local=name == "local-worker.toml")
    return _reseal(source, staged)
