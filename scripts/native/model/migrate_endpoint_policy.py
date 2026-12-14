"""Migrate an offline Pal DB using two builds of the native policy exporter.

Both builds must include the declared-export driver. No provider calls are made.
Only update an offline runtime with a backup, after a rehearsal on a copy.
"""
import argparse
import json
from pathlib import Path
import re
import sqlite3
import subprocess
import tempfile


def migrate_caps(original, row):
    caps = json.loads(original)
    route, wire = row["route"], row["wire_options"]
    facts = {key: wire[key] for key in (
        "instructions_are_suffix", "turn_scoped_instructions", "effort_updates",
    ) if key in wire}
    if row["cold_options"].get("always_adaptive"):
        facts["always_adaptive"] = True
    if row["effort_allowed"] is not None:
        facts["effort_allowed_levels"] = row["effort_allowed"]
    facts.update(count_input=bool(route["counter"]), max_input=route["max_input"],
                 standard_input=route["standard"])
    if "strategy_options" in caps:
        raise ValueError("strategy options already present")
    caps["strategy_options"] = facts
    caps["compaction_strategy"] = route["compact"]
    if route["window"]:
        caps["physical_context_window"] = route["window"]
    if "sampling_policy" in wire:
        sampling = wire["sampling_policy"]
        caps["sampling_policy"] = "supported" if sampling == "standard" else sampling
    if row.get("paid"):
        cache = dict(caps.get("prompt_cache") or {})
        if "paid_terms" in cache:
            raise ValueError("paid terms already present")
        cache["paid_terms"] = {
            ttl: dict(read=read, write=write, output=output, price=price, output_limit=limit)
            for ttl, (read, write, output, price, seconds, limit) in row["paid"].items()
        }
        caps["prompt_cache"] = cache
    return json.dumps(caps, ensure_ascii=False, allow_nan=False, separators=(",", ":"))


def inspect(build, path):
    result = subprocess.run([build / "native_model_host_driver", "--endpoint-policies",
                             path, build, "declared-export"], capture_output=True, timeout=60, check=True)
    receipt = json.loads(result.stdout)
    if receipt["code"]:
        raise ValueError((receipt["refused"], receipt["diagnostic"]))
    rows = {}
    for row in receipt["rows"]:
        # A change to the declaration necessarily changes both configuration hashes.
        del row["digest"], row["declaration_digest"]
        if row["endpoint_id"] in rows:
            raise ValueError("duplicate endpoint")
        rows[row["endpoint_id"]] = row
    return rows


def check_requests(connection, old, new, old_rows, new_rows):
    """Exercise actual shape images with in-memory HTTP and no access material."""
    checked = 0
    for key, model, levels in connection.execute(
        "SELECT endpoint_id,model_id,thinking_levels_blob FROM llm_endpoints"
    ):
        shape = old_rows[key]["shape"]
        if shape not in {"openai_response", "openai_completion", "anthropic_messages", "gemini_interactions"}:
            raise ValueError("unsupported offline fixture shape")
        for level in json.loads(levels):
            bodies = []
            for root, row in ((old, old_rows[key]), (new, new_rows[key])):
                options = dict(row["wire_options"])
                if root == new and row["cold_options"].get("always_adaptive"):
                    options["always_adaptive"] = True
                payload = json.dumps({"model": model, "level": level, "options": options})
                result = subprocess.run([new / "native_shape_image_offline_driver", "--encode-policy",
                                         shape, root / f"pal_model_{shape}.so"],
                                        input=payload.encode(), capture_output=True, timeout=10, check=True)
                bodies.append(result.stdout)
            if not bodies[0].strip() or bodies[0] != bodies[1]:
                raise ValueError(("encoded request mismatch", key, level))
            checked += 1
    return checked


def migrate(db, old, new, *, apply=False):
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "policies.db"
        with sqlite3.connect(path) as copy:
            copy.execute(db.execute("SELECT sql FROM sqlite_master WHERE name='llm_endpoints'").fetchone()[0])
            copy.execute("CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL)")
            source = db.execute("SELECT * FROM llm_endpoints")
            names = [col[0] for col in source.description]
            for record in source:
                row = dict(zip(names, record, strict=True))
                if not row["enabled"]:
                    raise ValueError("review disabled endpoints separately before migration")
                row["credential_ref"] = "pal.chatgpt:fixture" if row["auth_kind"] == "oauth" else "PAL_SYNTHETIC_HOST_KEY"
                copy.execute("INSERT INTO llm_endpoints VALUES(" + ",".join("?" * len(row)) + ")", list(row.values()))
            copy.commit()
            old_rows = inspect(old, path)
            # The old Messages codec inferred this fact after binding, so it
            # does not appear in the original cold descriptor.
            for key, model in copy.execute("SELECT endpoint_id,model_id FROM llm_endpoints"):
                before = old_rows[key]
                if before["shape"] == "anthropic_messages" and re.fullmatch(
                    r"(?:anthropic/)?claude-opus-5[.-]5(?:[.-][0-9]{8})?", model.lower()
                ):
                    before["cold_options"]["always_adaptive"] = True
            updates = [(migrate_caps(blob, old_rows[key]), key, blob)
                       for key, blob in copy.execute("SELECT endpoint_id,capabilities_blob FROM llm_endpoints")]
            if not updates or len(updates) != len(old_rows):
                raise ValueError("incomplete export")
            sql = "UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=? AND capabilities_blob=?"
            copy.executemany(sql, updates)
            copy.commit()
            new_rows = inspect(new, path)
            if old_rows != new_rows:
                changed = {key: [k for k in row.keys() | new_rows.get(key, {}).keys()
                                 if row.get(k) != new_rows.get(key, {}).get(k)]
                           for key, row in old_rows.items() if row != new_rows.get(key)}
                raise ValueError(("policy mismatch", changed))
            requests = check_requests(copy, old, new, old_rows, new_rows)
        if apply and db.executemany(sql, updates).rowcount != len(updates):
            raise ValueError("concurrent endpoint change")
        return len(updates), requests


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-root", required=True, type=Path)
    parser.add_argument("--old", required=True, type=Path)
    parser.add_argument("--new", required=True, type=Path)
    parser.add_argument("--apply-offline", action="store_true")
    args = parser.parse_args()
    mode = "rw" if args.apply_offline else "ro"
    uri = (args.runtime_root / "pal.sqlite3").resolve().as_uri()
    with sqlite3.connect(f"{uri}?mode={mode}", uri=True) as connection:
        connection.execute("BEGIN IMMEDIATE" if args.apply_offline else "BEGIN")
        count, requests = migrate(connection, args.old.resolve(), args.new.resolve(), apply=args.apply_offline)
    print(f"{count} policies and {requests} requests matched, applied={args.apply_offline}")
