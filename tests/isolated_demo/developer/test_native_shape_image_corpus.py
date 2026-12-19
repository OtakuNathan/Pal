"""Run recorded, offline streams through the actual four shape images.

The source-level decoder and SDK oracle tests still run separately. The image
test checks the extra ABI/stream joining boundary using a finite memory port;
no network, SDK credentials, resident, tools, or host execution are involved.
"""
from __future__ import annotations

from copy import deepcopy
import json
import os
import subprocess

import pytest

from tests.isolated_demo.developer.test_native_sdk_protocol import (
    CORPUS, GEMINI_CASES, RAW_CASES, RESPONSES_CASES, driver, response_frames, sse_frames,
)
from tests.isolated_demo.developer.test_native_independent_shape_protocol import (
    CASES, key,
)


def corpus():
    for case in RAW_CASES:
        yield case["id"], case["shape"], sse_frames((CORPUS / case["path"]).read_bytes()), False
    for row, index, frames in CASES:
        yield key((row, index, frames)), row["shape"], frames, row["stateless"]
    for case in RESPONSES_CASES:
        yield case["id"] + "-raw", "openai_response", response_frames(case["frames"]), False
        legal = deepcopy(case["frames"])
        legal[0]["response"]["status"] = "in_progress"
        yield case["id"] + "-legal-start", "openai_response", response_frames(legal), False
    for case in GEMINI_CASES:
        frames = [{"event": f["event"], "data": json.dumps(f["payload"])} for f in case["frames"]]
        yield case["id"], "gemini_interactions", frames, False


@pytest.mark.parametrize("case", list(corpus()), ids=lambda case: case[0])
def test_actual_image_joins_recorded_stream(driver, case):
    _, shape, frames, stateless = case
    binary = driver.with_name("native_shape_image_offline_driver")
    image = driver.with_name(f"pal_model_{shape}.so")
    if not image.is_file():
        # The same CMake module has a platform-specific suffix on macOS.
        image = driver.with_name(f"pal_model_{shape}.dylib")
    assert binary.is_file() and image.is_file()
    flags = ["stateless"] if stateless else []

    def invoke(command):
        completed = subprocess.run(command, input=json.dumps(frames), text=True,
                                   capture_output=True, timeout=15)
        assert completed.returncode == 0, completed.stderr
        return json.loads(completed.stdout)

    reference = invoke([str(driver), "--sdk-fixture", shape, *flags])
    actual = invoke([str(binary), "--sdk-fixture", shape, str(image), *flags])
    assert actual == reference


def test_resident_cache_diagnostics_join_and_heartbeat(driver):
    binary = driver.with_name("native_shape_image_offline_driver")
    image = driver.with_name("pal_model_openai_response.so")
    if not image.is_file():
        image = driver.with_name("pal_model_openai_response.dylib")
    run = subprocess.run([str(binary), "--responses-prefix", "openai_response", str(image), "diagnostics"],
                         env=os.environ | {"PAL_PROMPT_CACHE_DIAGNOSTICS": "1"},
                         text=True, capture_output=True, timeout=15)
    assert run.returncode == 0, run.stderr
    assert "never-log-fixture" not in run.stderr
    reports = [json.loads(line.removeprefix("pal-diag ")) for line in run.stderr.splitlines() if line.startswith("pal-diag ")]
    assert [report["response_id"] for report in reports] == ["fixture-response-1", "fixture-response-2", "fixture-response-5", "fixture-response-7"]
    first, second, after_heartbeat_and_side, _ = reports
    assert first["comparison_response_id"] is None
    assert first["wire_change"] == "first_request" and first["common_input_items"] is None
    assert first["cache_key_changed"] is None
    assert second["cache_key_changed"] is False and first["cache_key_hash"] == second["cache_key_hash"]
    assert second["request_id"] == "req_fixture"
    assert second["raw_usage"]["input_tokens_details.cached_tokens"] == 0
    assert second["raw_usage"]["input_tokens_details.cache_write_tokens"] == 0
    assert "input_tokens_details.cache_write_tokens" not in first["raw_usage"]
    assert all(len(point["fingerprint"]) == 64 for point in second["markers"])
    assert 0 < second["common_input_items"] < second["input_items"]
    assert second["first_changed_component"] == "history"
    for key in ("tools", "parameters", "stable"):
        assert first["component_hashes"][key] == second["component_hashes"][key]
    assert first["cache_write_input_tokens"] is None
    assert first["prompt_cache_diagnostics"] is None
    assert second["comparison_response_id"] == "fixture-response-1"
    assert second["cached_input_tokens"] == second["cache_write_input_tokens"] == 0
    assert second["prompt_cache_diagnostics"] == {"type": "cache_miss", "reason": "tools_changed",
                                                  "comparison_reusable_tokens": 42, "cache_missed_tokens": 40}
    assert second["event"] == "prompt_cache_diagnostics"
    assert isinstance(second["marker_scan_stopped"], bool) and second["markers"]
    assert after_heartbeat_and_side["comparison_response_id"] == "fixture-response-2"
