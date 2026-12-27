"""Verify the approved prompt and tool recovery edits in a pinned demo matrix.

This diagnostic only reads provider records. It cannot certify the strict
trace, the observable projection, or an installed resident.
"""
from __future__ import annotations

import argparse
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import re

from tests.native_support.demo.check_observable import CASES

LEGACY = "278746586f47da59a16db6e36b60e8378a3792bf"
GUIDANCE_HASH = "320dcd45c33d3ce4c1a366c5175c6a8325721324141ce03a9ca88bf987f93b3c"
GUIDANCE_END = "\n</pal_defaults>\n</operating_guidance>"
DIRECTORY = "Use read_tool only for directory entries"


# Exact changes already shipped by 52813311 and bd1d6cc3, before the
# Limited C++ experiment. Neither side is read from the provider under test.
GUIDANCE_EDITS = (
    (
        "- Local file tools already enforce digest-based read-before-edit and compare-and-swap checks, "
        "so do not reread unchanged files merely because another conversational turn began.",
        "- Prefer edit_file for targeted changes. Verify exact text and context using available source evidence "
        "(including rg, LSP, or shell). Use read_file when context is missing or uncertain. Never guess from line numbers. "
        "Check the patch and failed items. Overwriting an existing file with write_file requires a complete current read.",
    ),
    (
        "- For code investigation, use run_shell with rg -n to locate relevant definitions, then read_file "
        "with ranges around the hits. Stop searching once the evidence supports the next action.",
        "- For code investigation, use run_shell with rg -n to locate relevant definitions, then use read_file "
        "only if you need more context with ranges around the hits. Stop searching once the evidence supports the next action.",
    ),
    (
        "Recall relevant durable records when the task depends on information missing from the current "
        "context. For recurring failures or past repair decisions, use recall_memory kind=case with "
        "concrete error, symptom, or fix terms. A first error with sufficient evidence needs no memory "
        "search. Treat recalled cases as leads and check their applicability before acting.\n"
        "Memory tools define record maintenance. Preserve returned mem_ref values exactly, including "
        "prefixes such as fact: and case:.",
        "Recall relevant long-term memory when the task depends on information\n"
        "missing from the current context.\n\n"
        "For recurring failures or past repair decisions, use recall_memory\n"
        "with kind=case and concrete symptoms, errors or repair terms.\n"
        "A first error with sufficient evidence needs no memory search.\n"
        "Treat recalled cases as leads and check their applicability before acting.\n\n"
        "Store durable facts, preferences and useful repair experience in memory.\n"
        "Store reusable procedures in skills. Current runtime observations may become stale.",
    ),
)


# Independent expected values for the two failure fixtures. Keep the diagnostic
# separate from production formatting. These are the only permitted additions.
RECOVERY = {
    "revoked_tool": (
        "metric_record", "tool metric_record was refused at the authority check",
        "Stop here and report the blocker. Do not retry this operation.",
        {"effect": "not_started", "error_code": "revoked", "kind": "rejected", "retry": "do_not_retry"},
    ),
    "transport_loss": (
        "note_read", "tool issue lost its confirmation; do not repeat the effect",
        "Check the operation's actual state before retrying. If it cannot be verified, stop and ask the user.",
        {"effect": "unknown", "error_code": "transport", "kind": "failed", "retry": "reconcile_first"},
    ),
}


def recovery_text(script: str, original: str) -> str:
    _, message, hint, fields = RECOVERY[script]
    suffix = "\n\nTool result metadata: " + json.dumps(fields, sort_keys=True, separators=(",", ":"))
    assert original == message + suffix
    return message + "\n" + hint + suffix


def expected_prompt(old: str, root: Path, rule: str) -> str:
    archive = str(root / "reference-root/data/conversation-history")
    assert old.count(archive) == old.count(GUIDANCE_END) == old.count(DIRECTORY) == 1
    assert rule not in old
    for before, after in GUIDANCE_EDITS:
        assert old.count(before) == 1 and after not in old
        old = old.replace(before, after)
    return (old.replace(archive, str(root / "native-root/data/conversation-history"))
            .replace(GUIDANCE_END, "\n\n" + rule + GUIDANCE_END)
            .replace(DIRECTORY, DIRECTORY.replace("read_tool", "man_tool")))


def compare_request(old, new, root, rule, seen, *, script=None, number=1):
    # Keep the old records intact for the original independent verdict.
    expected = deepcopy(old)
    assert expected[1] is None and type(new[1]) is int and new[1] > 0
    expected[1] = new[1]  # Only the native lane records its local handle.
    for request, ids in zip((old, new), seen, strict=True):
        identity = request[7]["request_id"]
        assert re.fullmatch(r"llm_[0-9a-f]{32}", identity) and identity not in ids
        ids.add(identity)
    expected[7]["request_id"] = new[7]["request_id"]
    body = expected[3][1]
    if "system" in body:
        prompt, prefix, key = body["system"][1], expected[4][1], "text"
    else:
        prompt, prefix, key = body["messages"][0], expected[4][0], "content"
    assert prompt[key] == prefix[key]
    prompt[key] = prefix[key] = expected_prompt(prompt[key], root, rule)
    if script == "revoked_tool" and number == 2:
        failure = body["messages"][3]
        assert failure["role"] == "tool" and failure["tool_call_id"] == "call_1"
        text, = failure["content"]
        assert text["type"] == "text"
        text["text"] = recovery_text(script, text["text"])
    # JSON encoding distinguishes false, 0 and 0.0, which compare equal in Python.
    assert json.dumps(expected, sort_keys=True, allow_nan=False) == json.dumps(new, sort_keys=True, allow_nan=False)


def audit(directory: Path) -> int:
    # The verifier configures its own import paths when loading evidence.
    from tests.python_boundary_reference.verifier.conftest import (
        HEADER_NAME, WORKSPACE, committed, parse_pairs, read_lane,
    )

    rule = (WORKSPACE / "python/pal/shared/repository_guidance.txt").read_bytes()
    assert sha256(rule).hexdigest() == GUIDANCE_HASH
    rows = json.loads((directory / "observable-summary.json").read_text())
    assert [(r["script"], r["wire"]) for r in rows] == list(CASES)
    count = 0
    for row in rows:
        script, wire = row["script"], row["wire"]
        root = Path(row["run"]).resolve()
        assert root.parent == directory.resolve()
        package, digest = committed(script, wire)
        assert sha256(package.read_bytes()).hexdigest() == digest
        incarnations = 2 if script == "restart" else 1
        seen = (set(), set())
        for index in range(1, incarnations + 1):
            suffix = f"-{index}" if incarnations > 1 else ""
            log = (root / f"report/reference{suffix}.stderr").read_text()
            assert re.findall(r"^pal-native-reference: legacy reference revision (.+)$", log, re.M) == [LEGACY]
            lanes = []
            for role in ("reference", "native"):
                evidence = root / f"{role}-evidence"
                header = parse_pairs((evidence / HEADER_NAME).read_text(), "evidence header")
                assert header["origin"] == role and header["complete"] == "true"
                assert header["script"] == script and header["wire"] == wire
                assert header["corpus_sha256"] == digest and int(header["incarnations"]) == incarnations
                lane = read_lane(evidence, "provider", index)
                assert len(lane) == int(header[f"count.{index}.provider"])
                lanes.append(lane)
            for number, (old, new) in enumerate(zip(*lanes, strict=True), 1):
                try:
                    compare_request(old, new, root, rule.decode().strip(), seen, script=script, number=number)
                except AssertionError as exc:
                    raise ValueError(f"Unexpected provider delta at {script}/{wire} run {index} request {number}") from exc
                count += 1
        assert seen[0]
        print(script, wire, len(seen[0]), "strict", row["strict_code"], "observable", row["code"])
    return count


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    if not __debug__:
        parser.error("requires enabled assertions")
    print("Provider submissions explained", audit(parser.parse_args().directory))
