"""Run recorded, offline streams through the actual four shape images.

The source-level decoder and SDK oracle tests still run separately. The image
test checks the extra ABI/stream joining boundary using a finite memory port;
no network, SDK credentials, resident, tools, or host execution are involved.
"""
from __future__ import annotations

from copy import deepcopy
import json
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
