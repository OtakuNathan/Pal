"""Real native SQLite owner and independently pinned Python endpoint declaration."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest


def test_native_persisted_endpoint_declarations(tmp_path):
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not root or not legacy:
        pytest.skip("independent native host and pinned legacy checkout required")
    driver = Path(root).resolve() / "native_model_host_driver"
    legacy = Path(legacy).resolve()
    assert driver.exists() and (legacy / "src/pal/llm/endpoint_spec.py").exists()
    db = tmp_path / "fixture.sqlite"
    # The database and expected values are produced by the actual legacy
    # repository/factory in a separate process and import tree.
    legacy_program = """
import json, sys
from pathlib import Path
from pal.foundation.persistence import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.shared.json_values import thaw_json
database = PalV2Database(Path(sys.argv[1]))
database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
repo = LLMEndpointRepository()
def add(provider, model, shape, **changes):
    return repo.upsert(provider=provider, model_id=model, wire_shape=shape,
        base_url="https://fixture.invalid/v1", auth_kind="local_provider_auth", credential_ref="",
        thinking_levels_blob=["off", "low", "high"], default_thinking_level="low",
        input_modalities_blob=["text", "image"], output_modalities_blob=["text"], **changes)
add("fixture", "Unicode/模型", "openai_response", priority=2,
    capabilities_blob={"context_length": 10**400, "catalog_extension": {"large": 2**90, "nested": [10**400, "中文"]},
                       "native_model": {"assembly": "default_assembly", "replay_contract": "fixture:1",
                                        "features": ["unsigned_reasoning"], "options": {"fixture": 7}},
                       "sample_fixture": {"count": 4}, "replay_endpoint_aliases": {"old-id": "a"*64}})
add("other", "one", "anthropic_messages", priority=-1, capabilities_blob={"allow_long_context_pricing": False})
add("fixture", "disabled", "gemini_interactions", priority=0, enabled=False)
add("fixture", "compat", "openai_completion", priority=1)
print(json.dumps([LLMEndpointSpec.from_value(endpoint).to_payload() for endpoint in repo.list_all()], ensure_ascii=False))
database.close()
"""
    old = subprocess.run([sys.executable, "-c", legacy_program, str(db)], cwd=legacy,
                         env={**os.environ, "PYTHONPATH": f"{legacy / 'src'}:{legacy}"},
                         capture_output=True, text=True, timeout=30, check=True)
    expected = json.loads(old.stdout)
    # The image and discovery separation were added after the pinned
    # legacy core. Compare those additive fields against the current
    # validated Python contract, rather than pretend legacy defined them.
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.shared.json_values import thaw_json
    for row in expected:
        spec = LLMEndpointSpec.from_value(row)
        image = spec.native_model
        row["image"] = None if image is None else {
            "assembly": image.assembly, "common_strategy": image.common_strategy,
            "replay_contract": image.replay_contract, "features": sorted(image.features), "options": thaw_json(image.options),
        }
        row["request_capabilities"] = thaw_json(spec.request_capabilities)

    def read(inventory="all", *, memcheck=False):
        command = [str(driver), "--endpoint-declarations", str(db), inventory]
        if memcheck:
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
        result = subprocess.run(command,
                                env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python"},
                                capture_output=True, text=True, timeout=20, stdin=subprocess.DEVNULL)
        assert result.returncode == 0, (result.stdout, result.stderr)
        if memcheck:
            print(result.stderr)
        return json.loads(result.stdout)

    def compare(actual, expected_rows):
        assert actual["code"] == 0 and actual["field"] == 0 and not actual["refused"]
        assert [row["endpoint_id"] for row in actual["rows"]] == [row["endpoint_id"] for row in expected_rows]
        for native, legacy_row in zip(actual["rows"], expected_rows):
            assert json.loads(native.pop("capabilities_wire")) == legacy_row["capabilities_blob"]
            assert native == {key: legacy_row[key] for key in native}

    memcheck = os.environ.get("PAL_NATIVE_ENDPOINT_DECLARATION_MEMCHECK") == "1"
    compare(read(memcheck=memcheck), expected)
    compare(read("enabled"), [row for row in expected if row["enabled"]])
    # Every opaque member is still structurally checked, but an arbitrarily
    # wide number or exponent in the discovery envelope remains verbatim.
    with sqlite3.connect(db) as connection:
        encoded = '{"catalog_extension":{"wide":1' + "0"*400 + ',"lexical":1e99999},"sample_fixture":{"count":4}}'
        connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='fixture-Unicode/模型'", (encoded,))
    raw = read()["rows"][-1]
    assert raw["capabilities_wire"] == encoded and raw["request_capabilities"] == {"sample_fixture": {"count": 4}}

    def invalid(encoded, field):
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='fixture-Unicode/模型'", (encoded,))
        result = read()
        assert result["code"] == 2 and result["field"] == field and result["refused"] == "fixture-Unicode/模型"
        assert result["rows"] == [] and encoded not in result["diagnostic"]

    invalid('{"catalog_extension":[1,]}', 7)
    invalid('{"catalog_extension":{},"catalog\\u005fextension":{}}', 7)
    invalid('{"catalog_extension":{"text":"\\ud800"}}', 7)
    invalid('{"catalog_extension":{"a":1}} trailing', 7)
    invalid('{"unknown_policy":1' + "0"*400 + '}', 7)
    invalid('{"native_model":{"assembly":"../invalid","replay_contract":"fixture"}}', 8)
    invalid('{"replay_endpoint_aliases":{"alias":"not-a-digest"}}', 9)
    invalid('{"physical_context_window":0}', 4)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET capabilities_blob='{}', thinking_levels_blob='[\"invalid\"]' WHERE endpoint_id='fixture-Unicode/模型'")
    rejected = read()
    assert (rejected["code"], rejected["field"], rejected["rows"]) == (2, 5, [])
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET enabled=0 WHERE endpoint_id='fixture-Unicode/模型'")
    assert [row["endpoint_id"] for row in read("enabled")["rows"]] == ["other-one", "fixture-compat"]
    assert read(memcheck=memcheck)["code"] == 2
