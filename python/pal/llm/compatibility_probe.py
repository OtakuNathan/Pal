"""Directional replay evidence for the next published model catalogue."""
from __future__ import annotations

import argparse
from contextlib import closing
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import secrets
import sqlite3
import sys
from typing import Any

import httpx

from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef


CAPABILITIES = ("history", "reasoning", "compaction")
MAX_REQUESTS_PER_CHECK = 3
BASES = {"openai": "https://api.openai.com/v1", "openrouter": "https://openrouter.ai/api/v1"}
LIMIT = 512
Json = dict[str, Any]


@dataclass(frozen=True)
class Endpoint:
    name: str
    model: str
    url: str
    credential: str
    fingerprint: str


def endpoints(root: Path, source: str, target: str) -> tuple[Endpoint, Endpoint]:
    if source == target:
        raise ValueError("select two distinct endpoint IDs")
    path = root / "pal.sqlite3"
    with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)) as db:
        db.row_factory = sqlite3.Row
        rows = db.execute(
            "SELECT endpoint_id, provider, model_id, wire_shape, transport, base_url, auth_kind, "
            "credential_ref, capabilities_blob, thinking_levels_blob, supports_tools, created_at "
            "FROM llm_endpoints WHERE enabled=1 AND endpoint_id IN (?, ?)", (source, target)
        )
        by_id = {r["endpoint_id"]: dict(r) for r in rows}

    def resolve(name: str) -> Endpoint:
        row = by_id.get(name)
        if not row:
            raise ValueError("both endpoint IDs must exist and be enabled")
        url = (row["base_url"] or "").rstrip("/")
        if (url != BASES.get(row["provider"]) or row["wire_shape"] != "openai_response"
                or row["transport"] != "http" or row["auth_kind"] != "api_key_ref" or not row["credential_ref"]):
            raise ValueError("requires OpenAI or OpenRouter public HTTP Responses endpoints with API key references")
        digest = hashlib.sha256(json.dumps(row, sort_keys=True).encode()).hexdigest()
        return Endpoint(name, row["model_id"], url, row["credential_ref"], digest)

    return resolve(source), resolve(target)


def evidence(path: Path, pair: tuple[Endpoint, Endpoint], changes: dict[str, Json]) -> dict[str, Json]:
    result = {name: {"status": "unknown"} for name in CAPABILITIES}
    if not changes and not path.exists():
        return result
    if changes:
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    uri = path.as_uri() + ("?mode=rwc" if changes else "?mode=ro")
    keys = (pair[0].fingerprint, pair[1].fingerprint)
    with closing(sqlite3.connect(uri, uri=True)) as db, db:
        if changes:
            db.execute("""CREATE TABLE IF NOT EXISTS replay_v1 (
                source TEXT, target TEXT, capability TEXT, receipt TEXT NOT NULL,
                PRIMARY KEY(source, target, capability))""")
            db.executemany("INSERT OR REPLACE INTO replay_v1 VALUES (?, ?, ?, ?)",
                           [(*keys, name, json.dumps(row)) for name, row in changes.items()])
        for name, receipt in db.execute(
            "SELECT capability, receipt FROM replay_v1 WHERE source=? AND target=?", keys
        ):
            result[name] = json.loads(receipt)
    return result


class Unconfirmed(Exception):
    """Only fixed diagnostics may leave this probe."""


def post(client: httpx.Client, endpoint: Endpoint, token: str, items: list[Json],
         *, compact: bool = False, **options: Any) -> list[Json]:
    body = {"model": endpoint.model, "input": items}
    if not compact:
        body.update(store=False, max_output_tokens=LIMIT, reasoning={"effort": "low"}, **options)
    url = endpoint.url + ("/responses/compact" if compact else "/responses")
    try:
        response = client.post(url, json=body, headers={"Authorization": "Bearer " + token})
        if not response.is_success:
            if response.status_code in (400, 422):
                error = response.json().get("error", {})
                if error.get("code") == "invalid_encrypted_content":
                    raise Unconfirmed("invalid_encrypted_content")
            raise Unconfirmed(f"http_{response.status_code}")
        data = response.json()
        if not compact and (data.get("status") != "completed" or data.get("model") != endpoint.model):
            raise Unconfirmed("incomplete_or_model_mismatch")
        if compact and (data.get("model") not in (None, endpoint.model)
                        or data.get("status") not in (None, "completed")):
            raise Unconfirmed("incomplete_or_model_mismatch")
        output = data.get("output")
        if not isinstance(output, list) or not output or not all(isinstance(item, dict) for item in output):
            raise Unconfirmed("invalid_output")
        if len(json.dumps(output)) > 65536:
            raise Unconfirmed("oversize_output")
        return output
    except httpx.HTTPError:
        raise Unconfirmed("transport_failure") from None
    except (ValueError, AttributeError, TypeError, RecursionError):
        raise Unconfirmed("invalid_response") from None


def fixture(client: httpx.Client, endpoint: Endpoint, token: str, capability: str) -> tuple[list[Json], str]:
    ticket = "TEST" + secrets.token_hex(8)
    if capability == "history":
        history = [{"role": "user", "content": "Call get_ticket once."}]
        tool = {"type": "function", "name": "get_ticket", "description": "Return a test ticket.",
                "parameters": {"type": "object", "properties": {}, "additionalProperties": False}, "strict": True}
        output = post(client, endpoint, token, history, tools=[tool], tool_choice="required")
        if (len(output) != 1 or output[0].get("type") != "function_call" or output[0].get("name") != "get_ticket"
                or not output[0].get("call_id") or str(output[0].get("arguments")).strip() != "{}"):
            raise Unconfirmed("no_isolated_tool_call")
        history.extend(output)
        history.append({"type": "function_call_output", "call_id": output[0]["call_id"], "output": ticket})
    elif capability == "reasoning":
        history = [{"role": "user", "content": "Calculate 3571 times 6829 minus 2026. Reply with just the answer."}]
        output = post(client, endpoint, token, history, include=["reasoning.encrypted_content"])
        if not any(x.get("type") == "reasoning" and isinstance(x.get("encrypted_content"), str)
                   and x["encrypted_content"] for x in output):
            raise Unconfirmed("missing_encrypted_reasoning")
        history.extend(output)
        history.append({"role": "user", "content": "The test ticket is " + ticket})
    else:
        history = post(client, endpoint, token, [
            {"role": "user", "content": "Remember the ticket returned by the assistant."},
            {"role": "assistant", "content": "The ticket is " + ticket},
        ], compact=True)
        if not any(x.get("type") == "compaction" and isinstance(x.get("encrypted_content"), str)
                   and x["encrypted_content"] for x in history) or ticket in json.dumps(history):
            raise Unconfirmed("missing_or_visible_compaction_ticket")
    history.append({"role": "user", "content": "Reply with just the exact ticket, verbatim."})
    return history, ticket


def measure(client: httpx.Client, pair: tuple[Endpoint, Endpoint], keys: tuple[str, str], capability: str) -> Json:
    stage = "fixture"
    try:
        items, ticket = fixture(client, pair[0], keys[0], capability)
        for stage, endpoint, key in zip(("source_control", "target"), pair, keys, strict=True):
            output = post(client, endpoint, key, items)
            text = "".join(part["text"] for item in output if item.get("type") == "message"
                           and item.get("role") == "assistant" and isinstance(item.get("content"), list)
                           for part in item["content"] if isinstance(part, dict) and part.get("type") == "output_text"
                           and isinstance(part.get("text"), str))
            if text.strip() != ticket:
                raise Unconfirmed("ticket_mismatch")
    except Unconfirmed as exc:
        rejection = stage == "target" and capability != "history" and str(exc) == "invalid_encrypted_content"
        return {"status": "unsupported" if rejection else "unknown", "stage": stage, "reason": str(exc)}
    return {"status": "supported", "stage": stage, "reason": "ticket_verified"}


def run_probe(root: Path, args: argparse.Namespace) -> int:
    if args.declare and (args.capability == "all" or not args.evidence):
        raise ValueError("--declare requires one --capability and --evidence user|provider")
    if args.evidence and not args.declare:
        raise ValueError("--evidence requires --declare")
    selected = CAPABILITIES if args.capability == "all" else (args.capability,)
    path = root / "data" / "llm" / "compatibility.sqlite3"
    changes: dict[str, Json] = {}
    try:
        pair = endpoints(root, args.source, args.target)
        maximum = MAX_REQUESTS_PER_CHECK * len(selected)
        warning = (f"Paid probe may incur charges on both endpoints (up to {maximum} requests, "
                   f"{LIMIT} output tokens per generation, compact billed separately). "
                   "Only synthetic data and source responses are replayed. No cache inheritance is tested.")
        if args.accept_cost:
            print(f"{args.source} -> {args.target} ({args.capability}). {warning}", file=sys.stderr, flush=True)
            store = EncryptedFileSecretStore(root / "secrets.json")

            def key(endpoint: Endpoint) -> str:
                value = store.get_secret(SecretRef(*endpoint.credential.split(":", 1)))
                if not value or not value.isascii() or not value.isprintable():
                    raise ValueError("missing or invalid API key in the selected runtime secret store")
                return value

            keys = key(pair[0]), key(pair[1])
            with httpx.Client(timeout=40, follow_redirects=False) as client:
                for name in selected:
                    changes[name] = measure(client, pair, keys, name)
                    if changes[name].get("reason") in {"transport_failure", "http_401", "http_403", "http_429"}:
                        break
        elif args.declare:
            changes[args.capability] = {"status": args.declare}
        for receipt in changes.values():
            receipt.update(evidence=args.evidence or "probe", recorded_at=datetime.now(timezone.utc).isoformat())
        if changes and endpoints(root, args.source, args.target) != pair:
            raise ValueError("endpoint changed during check, evidence was not saved")
        current = evidence(path, pair, changes)
    except sqlite3.Error:
        raise ValueError("cannot read endpoint configuration or store local compatibility evidence") from None
    skipped = [name for name in selected if args.accept_cost and name not in changes]
    results = {name: current[name] for name in selected if name not in skipped}
    report = {
        "from": args.source, "to": args.target,
        "mode": "probe" if args.accept_cost else "declare" if args.declare else "preview",
        "warning": warning, "updated": list(changes), "skipped": skipped,
        "results": results, "changes_switch_policy": bool(changes),
        "effective_on": "next_catalogue_publication" if changes else None,
    }
    # Historical cache measurements are independent of paid replay checks.
    if "cache_observation" in current:
        report["prior_cache_observation"] = current["cache_observation"]
    print(json.dumps(report))
    if args.accept_cost and (skipped or any(row["status"] == "unknown" for row in results.values())):
        return 1
    return 0
