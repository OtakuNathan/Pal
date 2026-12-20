"""Read-only, data-only role view of enabled approved skills."""
from __future__ import annotations

from contextlib import closing
import json
from pathlib import Path
import sqlite3

from pal.skill.contracts import SKILL_STATUS_ACTIVE


_FIELDS = (
    "skill_id", "module_id", "title", "summary", "manual_text", "source_kind",
    "activation_terms_blob", "capability_refs_blob", "metadata_blob", "created_at", "updated_at",
)
_COLUMNS = ", ".join(_FIELDS)


def active_rows(db: Path) -> list[list[str]]:
    rows = []
    with closing(sqlite3.connect(db.resolve().as_uri() + "?mode=ro", uri=True)) as reader:
        for row in reader.execute(f"SELECT {_COLUMNS} FROM behavior_skills WHERE enabled=1 ORDER BY skill_id"):
            metadata = json.loads(row[8])
            if (metadata.get("status") or SKILL_STATUS_ACTIVE) == SKILL_STATUS_ACTIVE:
                rows.append(list(row))
    return rows


def install_view(db: sqlite3.Connection, rows: list[list[str]]) -> None:
    """Use only the trusted local schema. The caller owns the transaction."""
    if any(not isinstance(row, list) or len(row) != len(_FIELDS) or
           not all(isinstance(value, str) for value in row) or not row[0] or
           not isinstance(json.loads(row[6]), list) or not isinstance(json.loads(row[7]), list) or
           (json.loads(row[8]).get("status") or SKILL_STATUS_ACTIVE) != SKILL_STATUS_ACTIVE for row in rows):
        raise ValueError("Malformed role skill view")
    db.execute("DELETE FROM behavior_skills")
    placeholders = ",".join("?" for _ in _FIELDS)
    db.executemany(f"INSERT INTO behavior_skills({_COLUMNS},enabled) VALUES({placeholders},1)", rows)
