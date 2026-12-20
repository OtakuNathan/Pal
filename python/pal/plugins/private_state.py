"""Offline, reversible cutover for databases owned by individual sidecars.

The source is always read-only. A switch publishes a directory or a fresh
rollback database after all providers have been checked. A restart must
never replace live plugin state with an older snapshot.
"""
from __future__ import annotations

import argparse
from contextlib import closing
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import tempfile
from typing import Any

from peewee import SqliteDatabase

from pal.artifact.models import ArtifactHotStateModel, ArtifactRecordModel, ArtifactRepresentationModel
from pal.plugins.layout import BASELINE
from pal.proactive.models import ProactiveDefinitionModel, ProactiveRunModel
from pal.skill.models import SkillModel
from pal.web_search.models import WebSearchProviderModel

# Canonical schema comes from the package. Never import SQL, triggers, views,
# foreign attachments, or extension definitions from a private database.
SCHEMAS: dict[str, tuple[type, ...]] = {
    "skill": (SkillModel,),
    "artifact": (ArtifactRecordModel, ArtifactRepresentationModel, ArtifactHotStateModel),
    "web_search": (WebSearchProviderModel,),
    "proactive": (ProactiveDefinitionModel, ProactiveRunModel),
}
SELECTION = "active_web_search_provider_id"
SETTINGS = "pal_runtime_settings"
VERSION = BASELINE


def _reader(path: Path) -> sqlite3.Connection:
    if not path.is_file() or path.is_symlink():
        raise ValueError("Expected a regular source database")
    db = sqlite3.connect(path.absolute().as_uri() + "?mode=ro", uri=True)
    db.execute("PRAGMA trusted_schema=OFF")
    db.execute("PRAGMA query_only=ON")
    db.execute("BEGIN")
    return db


def _schema(db: SqliteDatabase, name: str) -> None:
    with db.bind_ctx(SCHEMAS[name], bind_refs=False, bind_backrefs=False):
        db.create_tables(SCHEMAS[name], safe=True)
    if name == "web_search":
        db.execute_sql(f"CREATE TABLE IF NOT EXISTS {SETTINGS}(setting_key TEXT PRIMARY KEY,"
                       "setting_value TEXT NOT NULL,updated_at TEXT NOT NULL)")


def _columns(db: sqlite3.Connection, table: str) -> list[str]:
    entry = db.execute("SELECT type FROM sqlite_schema WHERE name=?", (table,)).fetchone()
    if entry is None:
        return []
    if entry != ("table",):
        raise ValueError(f"Unexpected object for {table}")
    return [r[1] for r in db.execute(f'PRAGMA table_info("{table}")')]


def _project(src: sqlite3.Connection, dst: sqlite3.Connection | None, name: str) -> dict[str, Any]:
    rows = {}
    for model in (*SCHEMAS[name], *((None,) if name == "web_search" else ())):
        table = model._meta.table_name if model else SETTINGS
        columns = sorted(f.column_name for f in model._meta.sorted_fields) if model else ["setting_key", "setting_value", "updated_at"]
        available = _columns(src, table)
        if available and sorted(available) != columns:
            raise ValueError(f"Unrecognized columns for {table}. Migrate its schema before cutover")
        predicate = " WHERE setting_key=?" if table == SETTINGS else ""
        bound = (SELECTION,) if predicate else ()
        fields = ",".join(f'"{c}"' for c in columns)
        if dst is not None:
            if sorted(_columns(dst, table)) != columns:
                raise ValueError(f"Incompatible destination {table}")
            dst.execute(f'DELETE FROM "{table}"{predicate}', bound)
        digest = hashlib.sha256()
        count = 0
        if available:
            order = model._meta.primary_key.column_name if model else "setting_key"
            records = src.execute(f'SELECT {fields} FROM "{table}"{predicate} ORDER BY "{order}"', bound)
            for row in records:
                digest.update(repr(row).encode() + b"\n")
                count += 1
                if dst is not None:
                    marks = ",".join("?" for _ in columns)
                    dst.execute(f'INSERT INTO "{table}"({fields}) VALUES({marks})', row)
        rows[table] = {"count": count, "digest": digest.hexdigest()}
    return rows


def _check(db: sqlite3.Connection) -> None:
    if db.execute("PRAGMA quick_check").fetchall() != [("ok",)] or db.execute("PRAGMA foreign_key_check").fetchone():
        raise ValueError("Database did not pass integrity verification")


def _flush(directory: Path) -> None:
    fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def create_store(path: Path, name: str, source: sqlite3.Connection | None = None) -> dict[str, Any]:
    path.mkdir(mode=0o700)
    database = path / "pal.sqlite3"
    db = SqliteDatabase(database)
    try:
        with db.atomic():
            _schema(db, name)
            result = _project(source, db.connection(), name) if source else {}
            if source and result != _project(db.connection(), None, name):
                raise ValueError(f"Projection mismatch for {name}")
            _check(db.connection())
    finally:
        db.close()
    database.chmod(0o600)
    _flush(path)
    return result


def split(root: Path) -> dict[str, Any]:
    """Publish all stores together from one SQLite read snapshot, once."""
    target = root / "sidecars"
    if os.path.lexists(target):
        raise FileExistsError("Sidecar directory already present. Rebuilding would overwrite private state")
    staging = Path(tempfile.mkdtemp(dir=root, prefix=".sidecars-"))
    try:
        with closing(_reader(root / "pal.sqlite3")) as db:
            ledger = {"version": VERSION, "stores": {
                key: create_store(staging / key, key, db) for key in SCHEMAS
            }}
        (staging / "bunshin").mkdir(mode=0o700)
        with (staging / "baseline.json").open("x") as stream:
            json.dump(ledger, stream, sort_keys=True)
            stream.flush()
            os.fsync(stream.fileno())
        _flush(staging)
        staging.rename(target)
        _flush(root)
        return ledger
    finally:
        if staging.exists():
            shutil.rmtree(staging)


def rollback_copy(root: Path, destination: Path) -> dict[str, Any]:
    """Reconcile reviewed private records into a new offline database."""
    stores = root / "sidecars"
    ledger = json.loads((stores / "baseline.json").read_text())
    if ledger.get("version") != VERSION or set(ledger["stores"]) != set(SCHEMAS):
        raise ValueError("Bad baseline ledger")
    rows = {}
    with tempfile.TemporaryDirectory(dir=destination.parent, prefix=".reverse-") as tmp:
        path = Path(tmp) / "pal.sqlite3"
        with closing(_reader(root / "pal.sqlite3")) as db, closing(sqlite3.connect(path)) as writer:
            for key in SCHEMAS:
                if ledger["stores"][key] != _project(db, None, key):
                    raise ValueError(f"Conflicting legacy edits to {key}. Reconcile before rollback")
            db.backup(writer)
            writer.execute("PRAGMA journal_mode=DELETE")
        dst = SqliteDatabase(path)
        try:
            with dst.atomic():
                dst.execute_sql("PRAGMA trusted_schema=OFF")
                for name in SCHEMAS:
                    if (stores / name).is_symlink():
                        raise ValueError("Unsafe private root")
                    _schema(dst, name)
                    with closing(_reader(stores / name / "pal.sqlite3")) as source:
                        rows[name] = _project(source, dst.connection(), name)
                    if rows[name] != _project(dst.connection(), None, name):
                        raise ValueError(f"Rollback mismatch for {name}")
                _check(dst.connection())
        finally:
            dst.close()
        path.chmod(0o600)
        os.link(path, destination)
        _flush(destination.parent)
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-root", required=True, type=Path)
    parser.add_argument("--rollback-copy", type=Path)
    options = parser.parse_args()
    report = (rollback_copy(options.runtime_root, options.rollback_copy)
              if options.rollback_copy else split(options.runtime_root))
    print(json.dumps(report, sort_keys=True))
