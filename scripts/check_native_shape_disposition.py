#!/usr/bin/env python3
"""Fail-closed review ledger for the published discriminator/field inventory.

This is a policy review, not a claim that Python SDK schema checks are native
semantic admission. Every listed name needs an explicit disposition; a new
official branch or field fails the audit until reviewed. Nested structural
schemas and requiredness remain in official_shape_snapshot.json.
"""
from __future__ import annotations

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VOCAB = ROOT / "spec/llm/protocols/official_response_vocabulary.json"
LEDGER = ROOT / "spec/llm/protocols/profile_disposition.json"

# semantic: shape/phase/identity/finish/tool admission; metadata: retained
# non-authoritative data; echo: intentionally not used as authority or
# accounting; provider_failure: explicit refusal receipt; outside_profile:
# documented variant not enabled by the configured direct client profile.
# beta_inventory: beta shape is audited, not an advertised beta capability.
# pre-existing compatible standard subsequences remain eligible for parsing.
STATUSES = {"semantic", "metadata", "echo", "provider_failure",
            "outside_profile", "beta_inventory", "advisory"}


def partition(groups: dict, expected: set[str], label: str) -> dict[str, str]:
    seen = {}
    for disposition, names in groups.items():
        if disposition not in STATUSES:
            raise ValueError(f"{label}: unknown disposition {disposition}")
        for name in names.split():
            if name in seen:
                raise ValueError(f"{label}: duplicate {name}")
            seen[name] = disposition
    if set(seen) != expected:
        raise ValueError(f"{label}: unreviewed={sorted(expected - set(seen))}, stale={sorted(set(seen) - expected)}")
    return seen


def check() -> tuple[int, int]:
    families = json.loads(VOCAB.read_text())["families"]
    review = json.loads(LEDGER.read_text())
    if set(families) != set(review["families"]):
        raise ValueError("official family set changed: update explicit review")
    count = field_count = 0
    for family, records in families.items():
        entry = review["families"][family]
        classified = partition(entry["names"], set(records), family)
        count += len(classified)
        # An unenabled whole branch has no admitted fields. Its fields
        # inherit the explicit branch refusal, not an unreviewed default.
        # Keep the expected full field list for those branches as well so
        # the addition of any field in an existing schema fails review.
        full_fields = {f"{name}.{field}" for name, item in records.items()
                       for field in item.get("fields", ())}
        expected = set(entry.get("official_fields", ()))
        if expected != full_fields:
            raise ValueError(f"{family}: changed field tuples: added={sorted(full_fields - expected)}, removed={sorted(expected - full_fields)}")
        required = set()
        for name, item in records.items():
            if item.get("required") is True:
                required.add(name)
            elif isinstance(item.get("required"), list):
                required.update(f"{name}.{field}" for field in item["required"])
        if required != set(entry["required_fields"]):
            raise ValueError(f"{family}: official requiredness changed")
        admitted = {field for name, item in records.items()
                    if classified[name] not in {"outside_profile", "beta_inventory"}
                    for field in item.get("fields", ())}
        partition(entry.get("admitted_fields", {}), admitted, family + ": admitted fields")
        field_count += len(full_fields)
    return count, field_count


if __name__ == "__main__":
    names, fields = check()
    print(f"Official direct-profile review: {names} names, {fields} variant-field tuples")
