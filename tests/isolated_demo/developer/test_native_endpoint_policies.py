"""Cold typed policy compilation from the real legacy database and actual SOs."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest


def test_native_endpoint_policy_inventory(tmp_path):
    image_root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    legacy_root = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not image_root or not legacy_root:
        pytest.skip("actual native model build and pinned legacy checkout required")
    image_root, legacy_root = Path(image_root).resolve(), Path(legacy_root).resolve()
    driver = image_root / "native_model_host_driver"
    assert driver.exists()
    db = tmp_path / "policies.sqlite"
    legacy_program = """
import json, sys
from pathlib import Path
from pal.foundation.persistence import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.compaction import native_origin
from pal.llm.context_budget import counting_shape, physical_window, provider_input_maximum, standard_input_limit
database = PalV2Database(Path(sys.argv[1]))
database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
repo = LLMEndpointRepository()
def add(provider, model, shape, url, priority, **changes):
    return repo.upsert(provider=provider, model_id=model, wire_shape=shape, base_url=url, priority=priority,
        auth_kind="api_key_ref", credential_ref="FIXTURE_NOT_A_SECRET", context_window=100000, max_output_tokens=4096,
        thinking_levels_blob=["low", "high"], default_thinking_level="low", **changes)
add("fixture", "Unicode/模型", "openai_completion", "https://fixture.invalid/v1/", 4,
    capabilities_blob={"catalog_extension": {"wide": 10**400},
                       "native_model": {"assembly": "default_assembly", "replay_contract": "fixture:1", "options": {}}})
add("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", 1)
add("anthropic", "claude-sonnet-5-5", "anthropic_messages", "https://api.anthropic.com", 2)
add("google", "gemini-3.1-pro-preview", "gemini_interactions", "https://generativelanguage.googleapis.com/v1beta", 3,
    capabilities_blob={"continuation_mode": "auto"})
rows = []
for item in repo.list_enabled():
    spec = LLMEndpointSpec.from_value(item)
    rows.append({"payload": spec.to_payload(), "origin": native_origin(spec), "route": {
        "counter": str(counting_shape(spec) or ""), "window": physical_window(spec),
        "max_input": provider_input_maximum(spec) or 0, "standard": standard_input_limit(spec) or 0}})
print(json.dumps(rows, ensure_ascii=False))
database.close()
"""
    oracle = subprocess.run([sys.executable, "-c", legacy_program, str(db)], cwd=legacy_root,
                            env={**os.environ, "PYTHONPATH": f"{legacy_root / 'src'}:{legacy_root}"},
                            capture_output=True, text=True, timeout=30, check=True)
    expected = json.loads(oracle.stdout)
    # Pin the retired defaults in this legacy migration fixture. Keep the
    # independently computed Python oracle unchanged.
    with sqlite3.connect(db) as connection:
        for old in expected:
            source = old["payload"]
            if source["provider"] == "fixture":
                continue
            caps = dict(source["capabilities_blob"])
            facts = {"count_input": True}
            if source["provider"] == "openai":
                caps.update(compaction_strategy="openai_responses", physical_context_window=1050000)
                facts.update(max_input=922000, standard_input=272000,
                             effort_allowed_levels=["low", "medium", "high", "xhigh", "max"])
            elif source["provider"] == "anthropic":
                caps.update(physical_context_window=1000000)
                facts.update(effort_updates=True, turn_scoped_instructions=True)
            else:
                caps.update(physical_context_window=1048576)
                facts.update(standard_input=200000)
            caps["strategy_options"] = facts
            connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?",
                               (json.dumps(caps), source["endpoint_id"]))

    def read(mode="valid", *, memcheck=False):
        command = [str(driver), "--endpoint-policies", str(db), str(image_root), mode]
        if memcheck:
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
        result = subprocess.run(command, capture_output=True, text=True, timeout=45, stdin=subprocess.DEVNULL,
                                env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python"})
        assert result.returncode == 0, (result.stdout, result.stderr)
        if memcheck:
            print(result.stderr)
        return json.loads(result.stdout)

    memcheck = os.environ.get("PAL_NATIVE_ENDPOINT_POLICY_MEMCHECK") == "1"
    actual = read(memcheck=memcheck)
    assert actual["code"] == 0, actual
    assert [row["endpoint_id"] for row in actual["rows"]] == [row["payload"]["endpoint_id"] for row in expected]
    from pal.llm.compaction import native_origin
    from pal.llm.endpoint_spec import LLMEndpointSpec
    for native, old in zip(actual["rows"], expected):
        spec = LLMEndpointSpec.from_value(old["payload"])
        # The explicit image replay contract is a post-legacy addition.
        assert native["origin"] == native_origin(spec)
        if spec.native_model is None:
            assert native["origin"] == old["origin"]
        assert len(native["digest"]) == 64
        assert {key: native["route"][key] for key in old["route"]} == old["route"]
        assert native["shape"] == spec.wire_shape
        assert native["assembly"] == ("gemini_assembly" if spec.wire_shape == "gemini_interactions" else "default_assembly")
        assert native["strategy"] == "common_strategies"
    assert actual == read()
    assert actual["rows"][0]["route"]["compact"] == "openai_responses"
    assert actual["rows"][0]["effort_allowed"] == ["low", "medium", "high", "xhigh", "max"]
    assert actual["rows"][1]["wire_options"]["effort_updates"] is True
    assert actual["rows"][2]["wire_options"]["store"] is True
    assert [row["cold_options"]["api_key_access"]["header"] for row in actual["rows"]] == [
        "Authorization", "x-api-key", "x-goog-api-key", "Authorization"]
    assert actual["rows"][0]["cold_options"]["compact"] is True
    assert "cache_affinity" not in actual["rows"][2]["cold_options"]

    # On-demand messages compression is explicit and direct-API only.
    assert actual["rows"][1]["route"]["compact"] == "semantic_checkpoint"
    with sqlite3.connect(db) as connection:
        original, url = connection.execute("SELECT capabilities_blob,base_url FROM llm_endpoints WHERE provider='anthropic'").fetchone()
        updated = dict(json.loads(original), compaction_strategy="anthropic_messages")
        connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE provider='anthropic'", (json.dumps(updated),))
    selected = read()
    assert selected["code"] == 0, selected
    assert selected["rows"][1]["route"]["compact"] == "anthropic_messages"
    assert selected["rows"][1]["cold_options"]["compact"] is True
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET base_url='https://api.anthropic.com.invalid/v1' WHERE provider='anthropic'")
    assert read()["code"] != 0
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET capabilities_blob=?,base_url=? WHERE provider='anthropic'", (original, url))
    assert read() == actual

    # The new boot mode has one exact authority for logical model image
    # identity. It never guesses one for an older row without a declaration.
    absent = read("declared")
    assert absent["code"] == 4 and absent["rows"] == []
    assert "declaration required" in absent["diagnostic"]
    for mode in ("declared-ambiguous", "declared-bad-transport"):
        refused = read(mode)
        assert refused["code"] == 3 and not refused["rows"]

    # Populate explicit logical declarations on this private DB. The
    # selected SO and native digest must agree byte-for-byte with the
    # independently compiled manual deployment for every shape.
    with sqlite3.connect(db) as connection:
        original_caps = dict(connection.execute("SELECT endpoint_id,capabilities_blob FROM llm_endpoints"))
        for row in actual["rows"]:
            endpoint = row["endpoint_id"]
            cap = json.loads(original_caps[endpoint])
            if not cap.get("native_model"):
                cap["native_model"] = {"assembly": row["assembly"], "common_strategy": row["strategy"],
                                       "replay_contract": "fixture:declared", "options": {}}
                connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?", (json.dumps(cap), endpoint))
    explicit = read()
    declared = read("declared")
    assert declared == explicit and declared["code"] == 0
    assert read("declared-catalogue")["generation"] == 2
    assert read("declared-wrong-image")["code"] == 5
    with sqlite3.connect(db) as connection:
        endpoint = declared["rows"][0]["endpoint_id"]
        saved = connection.execute("SELECT capabilities_blob FROM llm_endpoints WHERE endpoint_id=?", (endpoint,)).fetchone()[0]
        changed = json.loads(saved)
        changed["native_model"]["assembly"] = "unregistered_assembly"
        connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?", (json.dumps(changed), endpoint))
    refused = read("declared")
    assert (refused["code"], refused["refused"], refused["rows"]) == (4, endpoint, [])
    with sqlite3.connect(db) as connection:
        connection.executemany("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?",
                               [(value, endpoint) for endpoint, value in original_caps.items()])

    revised = read("revision")
    assert revised["code"] == 0
    assert [row["origin"] for row in revised["rows"]] == [row["origin"] for row in actual["rows"]]
    assert [after["digest"] == before["digest"] for after, before in zip(revised["rows"], actual["rows"])] == [False, False, True, False]
    for mode, code in (("missing", 4), ("conflicting", 3), ("duplicate", 3), ("wrong-image", 5), ("wrong-assembly-name", 5)):
        rejected = read(mode)
        assert rejected["code"] == code and rejected["rows"] == [], (mode, rejected)
        if mode == "wrong-assembly-name":
            assert rejected["image_code"] == 3
    with sqlite3.connect(db) as connection:
        original = connection.execute("SELECT capabilities_blob FROM llm_endpoints WHERE endpoint_id='fixture-Unicode/模型'").fetchone()[0]
        changed = json.loads(original)
        changed["catalog_extension"] = {"different": 10**401}
        connection.execute("UPDATE llm_endpoints SET capabilities_blob=?, notes='new admin note' WHERE endpoint_id='fixture-Unicode/模型'",
                           (json.dumps(changed),))
    display_change = read()
    assert display_change["code"] == 0
    assert [row["digest"] for row in display_change["rows"]] == [row["digest"] for row in actual["rows"]]
    assert display_change["rows"][-1]["declaration_digest"] != actual["rows"][-1]["declaration_digest"]
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET thinking_levels_blob='[\"off\"]',default_thinking_level='off' WHERE endpoint_id='openai-gpt-6.2-sol'")
    disallowed = read()
    assert (disallowed["code"], disallowed["refused"], disallowed["rows"]) == (6, "openai-gpt-6.2-sol", [])
    assert "assembly vocabulary" in disallowed["diagnostic"]
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET thinking_levels_blob='[\"low\",\"high\"]',default_thinking_level='low' WHERE endpoint_id='openai-gpt-6.2-sol'")
        connection.execute("UPDATE llm_endpoints SET max_output_tokens=200000 WHERE endpoint_id='fixture-Unicode/模型'")
    oversized = read()
    assert (oversized["code"], oversized["refused"], oversized["rows"]) == (6, "fixture-Unicode/模型", [])
    assert "physical context" in oversized["diagnostic"]
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET max_output_tokens=4096 WHERE endpoint_id='fixture-Unicode/模型'")
    # Persisted malformed strategy declarations previously slipped through
    # the independent native inventory even though the legacy endpoint
    # factory refused them. Exercise the actual SO, not a facade check.
    endpoint = "openai-gpt-6.2-sol"
    invalid_strategies = [
        ({"continuation_mode": "unknown"}, "continuation mode"),
        ({"continuation_mode": None}, "continuation mode"),
        ({"request_instruction_mode": "unknown"}, "instruction mode"),
        ({"request_instruction_mode": "turn_scoped"}, "instruction mode"),
        ({"request_instruction_mode": "interaction"}, "instruction mode"),
        ({"sampling_policy": "unknown"}, "sampling policy"),
        ({"reasoning_context": "unknown"}, "reasoning context"),
    ]
    oracle_payload = next(row["payload"] for row in expected if row["payload"]["endpoint_id"] == endpoint)
    legacy_check = """
import json, sys
from pal.llm.endpoint_spec import LLMEndpointSpec, LLMEndpointSpecError
payload = json.loads(sys.stdin.read())
try:
    LLMEndpointSpec.from_value(payload)
except LLMEndpointSpecError:
    print("refused")
else:
    print("accepted")
"""
    with sqlite3.connect(db) as connection:
        original = connection.execute("SELECT capabilities_blob FROM llm_endpoints WHERE endpoint_id=?", (endpoint,)).fetchone()[0]
    for fields, diagnostic in invalid_strategies:
        portable_payload = {**oracle_payload, "capabilities_blob": fields}
        oracle = subprocess.run([sys.executable, "-c", legacy_check], cwd=legacy_root,
            input=json.dumps(portable_payload), capture_output=True, text=True, timeout=30, check=True,
            env={**os.environ, "PYTHONPATH": f"{legacy_root / 'src'}:{legacy_root}"})
        assert oracle.stdout.strip() == "refused"
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?",
                               (json.dumps(fields), endpoint))
        rejected = read()
        assert (rejected["code"], rejected["refused"], rejected["rows"]) == (6, endpoint, [])
        assert diagnostic in rejected["diagnostic"]
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?", (original, endpoint))
    assert read()["code"] == 0
    # Valid generic control modes must not become a shape allowlist
    # failure. Null reasoning context has no semantic wire effect.
    for endpoint, mode in (("fixture-Unicode/模型", "full"),
                           ("anthropic-claude-sonnet-5-5", "auto"),
                           ("google-gemini-3.1-pro-preview", "auto")):
        fields = {"continuation_mode": mode, "reasoning_context": None,
                  "compaction_strategy": "semantic_checkpoint"}
        portable_payload = next(row["payload"] for row in expected if row["payload"]["endpoint_id"] == endpoint)
        portable_payload = {**portable_payload, "capabilities_blob": {**portable_payload["capabilities_blob"], **fields}}
        oracle = subprocess.run([sys.executable, "-c", legacy_check], cwd=legacy_root,
            input=json.dumps(portable_payload), capture_output=True, text=True, timeout=30, check=True,
            env={**os.environ, "PYTHONPATH": f"{legacy_root / 'src'}:{legacy_root}"})
        assert oracle.stdout.strip() == "accepted"
        with sqlite3.connect(db) as connection:
            original = connection.execute("SELECT capabilities_blob FROM llm_endpoints WHERE endpoint_id=?", (endpoint,)).fetchone()[0]
            candidate = {**json.loads(original), **fields}
            connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?",
                               (json.dumps(candidate), endpoint))
        accepted = read()
        assert accepted["code"] == 0, accepted
        row = next(row for row in accepted["rows"] if row["endpoint_id"] == endpoint)
        assert row["route"]["compact"] == "semantic_checkpoint"
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?", (original, endpoint))
    # Strict policy was actually evaluated by the selected image rather than
    # a successful parse of an unknown provider capability.
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='fixture-Unicode/模型'",
                           (json.dumps({"sample_unknown_capability": True}),))
    rejected = read(memcheck=memcheck)
    assert (rejected["code"], rejected["refused"], rejected["rows"]) == (6, "fixture-Unicode/模型", [])
    assert rejected["diagnostic"] == "unsupported native endpoint capability"
    # This passive operation does not mutate settings or mount a provider.
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT COUNT(*) FROM pal_runtime_settings").fetchone()[0] == 0


def test_native_persisted_catalogue_publication(tmp_path):
    image_root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    legacy_root = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not image_root or not legacy_root:
        pytest.skip("actual native model build and pinned legacy checkout required")
    image_root, legacy_root = Path(image_root).resolve(), Path(legacy_root).resolve()
    db = tmp_path / "catalogue.sqlite"
    program = """
import json, sys
from pathlib import Path
from pal.foundation.persistence import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.compaction import native_origin
from pal.llm.replay_compatibility import compatible_replay_bindings
from pal.llm.model_adapter import bind_model_adapter
database = PalV2Database(Path(sys.argv[1]))
database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
repo = LLMEndpointRepository()
def add(provider, model, priority, *, key="SYNTHETIC_REF", **extra):
    return repo.upsert(provider=provider, model_id=model, wire_shape="openai_response",
        base_url="https://api.openai.com/v1", priority=priority, auth_kind="api_key_ref", credential_ref=key,
        context_window=100000, max_output_tokens=4096, thinking_levels_blob=["low","high"],
        default_thinking_level="low", **extra)
target = add("openai","gpt-6.2-sol",0)
add("mirror","gpt-6.2-sol",1)
origin = native_origin(LLMEndpointSpec.from_value(target))
add("openai","gpt-6.2-sol",0, capabilities_blob={"replay_endpoint_aliases":{"old-route":origin,"mirror-gpt-6.2-sol":origin},
                                               "catalog_extension":{"wide":10**400}})
for index, suffix in enumerate(("sol","terra","luna"),2):
    add("openai","gpt-5.6-"+suffix,index)
add("foreign","gpt-5.6-sol",6,key="OTHER_SYNTHETIC_REF")
rows = [LLMEndpointSpec.from_value(row) for row in repo.list_enabled()]
print(json.dumps([{"endpoint":row.endpoint_id,"origin":native_origin(row),"bindings":compatible_replay_bindings(row,rows),
                   "capabilities":row.to_payload()["capabilities_blob"],
                   "compact_mode":bind_model_adapter(row).compaction_strategy} for row in rows],ensure_ascii=False))
database.close()
"""
    expected = subprocess.run([sys.executable, "-c", program, str(db)], cwd=legacy_root,
                              env={**os.environ, "PYTHONPATH": f"{legacy_root / 'src'}:{legacy_root}"},
                              capture_output=True, text=True, timeout=30, check=True)
    legacy = json.loads(expected.stdout)
    with sqlite3.connect(db) as connection:
        for old in legacy:
            caps = old["capabilities"]
            caps["compaction_strategy"] = old["compact_mode"]
            if "gpt-5.6-" in old["endpoint"]:
                caps["strategy_options"] = {"replay_family": "fixture-reviewed-family"}
            connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?",
                               (json.dumps(caps), old["endpoint"]))
    command = [str(image_root / "native_model_host_driver"), "--endpoint-policies", str(db), str(image_root), "catalogue"]
    result = subprocess.run(command, capture_output=True, text=True, timeout=60,
                            env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python"})
    assert result.returncode == 0, (result.stdout, result.stderr)
    actual = json.loads(result.stdout)
    assert actual["generation"] == 2
    assert [row["endpoint"] for row in actual["rows"]] == [row["endpoint"] for row in legacy]
    for native, old in zip(actual["rows"], legacy):
        assert native["metadata"]["route_origin"] == old["origin"]
        assert native["metadata"]["replay_compatible_bindings"] == old["bindings"]
        assert native["accepted"] == len(old["bindings"])
        assert native["compact_mode"] == ("opaque_window" if old["compact_mode"] == "openai_responses" else "semantic_checkpoint")
        assert 0 < native["compact_visible_tokens"] <= 20000
        assert json.loads(native["metadata"]["capabilities_wire"]) == old["capabilities"]
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT COUNT(*) FROM pal_runtime_settings").fetchone()[0] == 0
        connection.execute("INSERT INTO pal_runtime_settings(setting_key,setting_value,updated_at) VALUES(?,?,?)",
                           ("active_llm_endpoint_id", "openai-gpt-6.2-sol", "fixture-time"))
    from pal.llm.cache_reminder import reminder_binding
    binding = reminder_binding(endpoint_id="openai-gpt-6.2-sol", model_id="gpt-6.2-sol",
                               provider_id="openai", wire_shape="openai_response", base_url="https://api.openai.com/v1")
    observed = subprocess.run([*command[:-1], "reminder-catalogue", binding], capture_output=True, text=True, timeout=60,
                              env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python"})
    assert observed.returncode == 0 and "cold reminder observation passed" in observed.stdout, (observed.stdout, observed.stderr)


def test_actual_model_image_owns_paid_carrier_capability():
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("actual model image build is required")
    image_root = Path(root).resolve()
    result = subprocess.run([str(image_root / "native_model_host_driver"), "--paid-capability",
                             str(image_root / "pal_model_default_assembly.so")],
                            capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert "paid carrier capability passed" in result.stdout
