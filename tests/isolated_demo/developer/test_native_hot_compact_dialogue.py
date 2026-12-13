"""Private actual native Dialogue/Memory hot Compact transaction."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import subprocess

import pytest

from tests.isolated_demo.developer.test_native_bundle_deployment import (
    DECLARATION, _build, _environment, _seed, provider, compact_gate,
)  # noqa: F401


@pytest.mark.parametrize("provider", ["cache_hot_compact"], indirect=True)
@pytest.mark.parametrize("outcome", ["success", "cancel-opening", "cancel-joining", "too-late"])
def test_native_paid_hot_compact_dialogue(tmp_path, provider, outcome):
    build = _build()
    root = tmp_path / "runtime"
    url, seen = provider
    declaration = {"native_model": {**DECLARATION["native_model"], "assembly": "fixture_paid_assembly"},
                   "prompt_cache": {"protocol": "openai_responses_explicit", "mode": "explicit", "reminder_ttl_seconds": 11}}
    db = _seed(root, url, declaration)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET wire_shape='openai_response',context_window=100000")
        connection.executemany("INSERT INTO pal_runtime_settings VALUES(?,?,?)", [
            ("cache_warm_deadline_min_prefix_tokens", "1024", "fixture"),
            ("cache_warm_deadline_lead_seconds", "30", "fixture"),
            ("cache_policy_mode", "keep-alive", "fixture"),
        ])
    command = [str(build / "native_dialogue_driver"), "--paid-compact", str(root), str(db),
               str(build / "pal_model_openai_response.so"), outcome]
    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    result = subprocess.run(command, capture_output=True, text=True, env=_environment(), timeout=60)
    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
        print(result.stderr)
    assert result.returncode == 0 and "native paid compact dialogue passed" in result.stdout, (result.stdout, result.stderr, seen)
    installed = outcome in {"success", "too-late"}
    assert len(seen) == (4 if installed else 2 if outcome == "cancel-opening" else 3)
    assert seen[0]["max_output_tokens"] == 64 and seen[1]["max_output_tokens"] == 16
    assert all(not item.get("tools") for item in seen)
    assert "first private paid question" in json.dumps(seen[0])
    if len(seen) > 2:
        compact = json.dumps(seen[2])
        assert "Produce a bounded continuity checkpoint" in compact
        assert "first private paid question" in compact and "native fixed prompt" in compact
        assert "native updated prompt" not in compact
    if installed:
        next_request = json.dumps(seen[-1])
        assert "native updated prompt" in next_request and "Private hot checkpoint" in next_request
        assert "next private question" in next_request and "native fixed prompt" not in next_request
