"""Cold native configuration insertion, compared with the persisted legacy owner."""
from contextlib import closing
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys

import pytest

from tests.isolated_demo.developer.test_native_endpoint_inspect import app, seed, invoke as list_endpoints
from tests.isolated_demo.developer.test_native_endpoint_mutation import diagnostic, dump_state, setup
from tests.isolated_demo.developer.test_native_bundle_deployment import compact_gate, provider, relocated_bundle, _run
from tests.isolated_demo.developer.test_native_dialogue import create_identity_profile


def declaration():
    return dict(
        endpoint_id="fixture-new", provider="fixture", model_id="new", display_name="测试",
        wire_shape="openai_completion", transport="http", base_url="https://example.invalid/v1",
        auth_kind="api_key_ref", credential_ref="SYNTHETIC_NEVER_READ", context_window=4096,
        max_output_tokens=64, thinking_levels_blob=["off", "high"], default_thinking_level="off",
        supports_tools=False, supports_streaming=False, supports_vision=False,
        input_modalities_blob=["text"], output_modalities_blob=["text"], priority=-2, enabled=True,
        capabilities_blob={"native_model": {"assembly": "default_assembly", "replay_contract": "fixture:1"},
                           "catalog_extension": {"wide": 2**150 + 17}},
        notes=None,
    )


def invoke(root, *, data=None, path=None, executable=None):
    if path is None:
        path = root / "declaration.json"
        path.write_text(json.dumps(declaration(), ensure_ascii=False) if data is None else data)
    command = [str(executable or app()), "llm", "add", "--declaration", str(path), "--runtime-root", str(root)]
    if os.environ.get("PAL_NATIVE_ENDPOINT_MUTATION_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
    result = subprocess.run(command, capture_output=True, text=True,
                            env=dict(os.environ, PYTHONPATH="/not-a-python-runtime"), timeout=30)
    assert result.returncode != 99, result.stderr
    return result


def row(root):
    with closing(sqlite3.connect(root / "pal.sqlite3")) as db:
        db.row_factory = sqlite3.Row
        value = dict(db.execute("SELECT * FROM llm_endpoints WHERE endpoint_id='fixture-new'").fetchone())
    assert value.pop("created_at") == value.pop("updated_at")
    for key in ("thinking_levels_blob", "input_modalities_blob", "output_modalities_blob", "capabilities_blob"):
        value[key] = json.loads(value[key])
    return value


def test_native_insert_preserves_exact_existing_configuration_and_pinned_repository(tmp_path):
    native = tmp_path / "native"
    portable = tmp_path / "legacy"
    setup(native)
    shutil.copytree(native, portable)
    before = dump_state(native)
    result = invoke(native)
    assert result.returncode == 0, result.stderr
    assert "not verified" in result.stdout
    assert "SYNTHETIC_NEVER_READ" not in result.stdout + result.stderr
    observed = dump_state(native)
    assert [item for item in observed[0] if item[0] != "fixture-new"] == before[0]
    assert observed[1:] == before[1:]
    assert row(native) == declaration()
    duplicate = invoke(native)
    assert duplicate.returncode == 2 and diagnostic(duplicate)["stage"] == "exists"
    assert dump_state(native) == observed
    listing = list_endpoints(native, "--all", "--json")
    assert listing.returncode == 0, listing.stderr
    assert json.loads(listing.stdout)["items"][0]["capabilities"]["catalog_extension"]["wide"] == 2**150 + 17
    path = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not path:
        pytest.skip("pinned independent legacy checkout not supplied")
    legacy = Path(path).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    prior = subprocess.run([sys.executable, "-c", """
import json, sys
from pathlib import Path
from pal.foundation.persistence import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository
db = PalV2Database(Path(sys.argv[1]))
db.initialize((LLMEndpointModel, PalRuntimeSettingModel))
try:
    LLMEndpointRepository().upsert(**json.loads(sys.stdin.read()))
finally:
    db.close()
""", str(portable / "pal.sqlite3")], input=json.dumps(declaration()), text=True, capture_output=True,
        cwd=legacy, env=dict(os.environ, PYTHONPATH=str(legacy / "src")), timeout=15)
    assert prior.returncode == 0, prior.stderr
    assert row(native) == row(portable)
    assert dump_state(portable)[1:] == observed[1:]


@pytest.mark.parametrize("case", ["identity", "unknown", "missing", "integer_bool", "wide_int", "missing_image",
                                  "duplicate_key", "nested_duplicate", "wrong_level", "noncanonical_list",
                                  "wrong_shape", "unknown_image", "unknown_strategy", "incompatible_assembly", "unknown_capability",
                                  "bad_transport", "output_capacity", "effort_vocabulary", "bad_configuration", "abort", "rollback", "ignore", "other_write", "rewrite",
                                  "held_lease", "marker", "symlink", "fifo", "oversized"])
def test_native_insert_refusal_preserves_existing_configuration(tmp_path, case):
    from pal.packages.process import runtime_lease

    setup(tmp_path)
    data = declaration()
    if case == "identity":
        data["endpoint_id"] = "fixture-inconsistent"
    elif case == "unknown":
        data["unexpected"] = "private fixture text"
    elif case == "missing":
        del data["notes"]
    elif case == "integer_bool":
        data["enabled"] = 1
    elif case == "wide_int":
        data["priority"] = 2**63
    elif case == "missing_image":
        del data["capabilities_blob"]["native_model"]
    elif case == "wrong_level":
        data["default_thinking_level"] = "highish"
    elif case == "noncanonical_list":
        data["input_modalities_blob"] = ["text", "text"]
    elif case == "wrong_shape":
        data["wire_shape"] = "unknown"
    elif case == "unknown_image":
        data["capabilities_blob"]["native_model"]["assembly"] = "unregistered_assembly"
    elif case == "unknown_strategy":
        data["capabilities_blob"]["native_model"]["common_strategy"] = "unregistered_strategy"
    elif case == "incompatible_assembly":
        data["capabilities_blob"]["native_model"]["assembly"] = "deepseek_assembly"
    elif case == "unknown_capability":
        data["capabilities_blob"]["sample_unknown_capability"] = True
    elif case == "bad_transport":
        data["transport"] = "websocket"
    elif case == "output_capacity":
        data["max_output_tokens"] = 999999
    elif case == "effort_vocabulary":
        data.update(endpoint_id="openai-gpt-6.2-sol", provider="openai", model_id="gpt-6.2-sol",
                    wire_shape="openai_response", base_url="https://api.openai.com/v1",
                    thinking_levels_blob=["off"], default_thinking_level="off")
        data["capabilities_blob"]["strategy_options"] = {"effort_allowed_levels": ["low", "high"]}
    elif case == "bad_configuration":
        (tmp_path / "config.toml").write_text("[malformed")
    elif case in {"abort", "rollback", "ignore", "other_write", "rewrite"}:
        with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
            if case in {"abort", "rollback", "ignore"}:
                action = "RAISE(IGNORE)" if case == "ignore" else f"RAISE({case.upper()}, 'fixture refusal')"
                db.execute(f"CREATE TRIGGER fixture_trigger BEFORE INSERT ON llm_endpoints BEGIN SELECT {action}; END")
            else:
                statement = ("UPDATE pal_runtime_settings SET setting_value='altered'" if case == "other_write"
                             else "UPDATE llm_endpoints SET notes='altered' WHERE endpoint_id=NEW.endpoint_id")
                db.execute(f"CREATE TRIGGER fixture_trigger AFTER INSERT ON llm_endpoints BEGIN {statement}; END")
    elif case == "marker":
        (tmp_path / "endpoint-id-migration.json").write_text("{}")
    encoded = json.dumps(data)
    if case == "duplicate_key":
        encoded = encoded[:-1] + ',"enabled":false}'
    elif case == "nested_duplicate":
        encoded = encoded.replace('"wide":', '"wide": 0, "wide":')
    path = None
    if case in {"symlink", "fifo", "oversized"}:
        path = tmp_path / "special"
        if case == "symlink":
            target = tmp_path / "actual.json"
            target.write_text(encoded)
            path.symlink_to(target)
        elif case == "fifo":
            os.mkfifo(path)
        else:
            path.write_bytes(b" " * (1024 * 1024 + 1))
    before = dump_state(tmp_path)
    if case == "held_lease":
        with runtime_lease(tmp_path):
            result = invoke(tmp_path, data=encoded)
    else:
        result = invoke(tmp_path, data=encoded, path=path)
    assert result.returncode == 2 and result.stdout == "", result
    receipt = diagnostic(result)
    assert receipt["extent"] == 0
    assert receipt["stage"] == {
        "wrong_shape": "policy", "unknown_image": "policy", "unknown_strategy": "policy",
        "incompatible_assembly": "policy", "unknown_capability": "policy", "bad_transport": "policy",
        "output_capacity": "policy", "effort_vocabulary": "policy", "bad_configuration": "configuration", "abort": "endpoint", "rollback": "endpoint", "ignore": "endpoint",
        "other_write": "verify", "rewrite": "verify", "held_lease": "root_lock", "marker": "endpoint_migration",
    }.get(case, "input")
    if receipt["stage"] == "policy":
        assert receipt["registry_joined"] is True and receipt["registry_close"] == 0
    assert dump_state(tmp_path) == before
    assert "private fixture text" not in result.stderr and "SYNTHETIC_NEVER_READ" not in result.stderr
    with runtime_lease(tmp_path):
        pass


# Use the actual independent executable, actual bundle images and a private
# loopback provider. No testing-only catalogue injector on the startup path.
def test_insert_then_independent_native_select_generate_and_restore(tmp_path, provider):
    root = tmp_path / "runtime"
    root.mkdir()
    seed(root, empty=True)
    create_identity_profile(root / "pal.sqlite3")
    (root / "config.toml").write_text("[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n[llm]\nrequest_timeout_seconds=3\n")
    url, requests = provider
    candidate = {**declaration(), "base_url": url, "credential_ref": "PAL_SYNTHETIC_HOST_KEY"}
    result = invoke(root, data=json.dumps(candidate))
    assert result.returncode == 0, result.stderr
    assert requests == []
    first = _run(app(), root, "/model fixture-new off\n/confirm\nfirst question\n/quit\n")
    assert [event["event"] for event in first] == ["ready", "advice", "selected", "reply", "closed"], first
    assert first[2]["endpoint"] == "fixture-new"
    assert first[3]["text"] == "answer 1" and first[3]["checkpoint"] == 1
    resumed = _run(app(), root, "second question\n/quit\n")
    assert resumed[0]["restored"] and resumed[0]["checkpoint"] == 1
    assert resumed[1]["text"] == "answer 2" and resumed[1]["checkpoint"] == 2
    assert len(requests) == 2



@pytest.mark.parametrize("shape,assembly", [
    ("openai_completion", "default_assembly"),
    ("openai_response", "default_assembly"),
    ("anthropic_messages", "default_assembly"),
    ("gemini_interactions", "gemini_assembly"),
])
def test_insert_admits_all_four_actual_shape_descriptors(tmp_path, shape, assembly):
    setup(tmp_path)
    candidate = declaration()
    candidate["wire_shape"] = shape
    candidate["capabilities_blob"]["native_model"]["assembly"] = assembly
    result = invoke(tmp_path, data=json.dumps(candidate))
    assert result.returncode == 0, result.stderr
    assert row(tmp_path) == candidate


@pytest.mark.parametrize("image", ["valid", "missing", "wrong_descriptor"])
def test_insert_uses_actual_relocated_bundle_images(tmp_path, relocated_bundle, image):
    executable, image_dir = relocated_bundle
    root = tmp_path / "runtime"
    setup(root)
    before = dump_state(root)
    shape = next(image_dir.glob("pal_model_openai_completion.*"))
    if image == "missing":
        shape.unlink()
    elif image == "wrong_descriptor":
        shutil.copyfile(next(image_dir.glob("pal_model_openai_response.*")), shape)
    result = invoke(root, executable=executable)
    if image == "valid":
        assert result.returncode == 0, result.stderr
        assert row(root) == declaration()
    else:
        assert result.returncode == 2 and result.stdout == ""
        receipt = diagnostic(result)
        assert receipt["stage"] == ("bundle" if image == "missing" else "policy")
        assert receipt["extent"] == 0
        if image == "wrong_descriptor":
            assert receipt["image_code"] == 3 and receipt["registry_joined"] is True
        assert dump_state(root) == before


@pytest.mark.parametrize("valid", [True, False])
def test_insert_subscription_declaration_uses_model_so_without_opening_credentials(tmp_path, valid):
    setup(tmp_path)
    original = dump_state(tmp_path)
    candidate = declaration()
    candidate.update(endpoint_id="openai-gpt-6.2-sol", provider="openai", model_id="gpt-6.2-sol",
                     wire_shape="openai_response", base_url="https://api.openai.com/v1",
                     transport="websocket", auth_kind="oauth", credential_ref="pal.chatgpt:fixture-account",
                     thinking_levels_blob=["low", "high"], default_thinking_level="low")
    candidate["capabilities_blob"].update(access_profile="openai_chatgpt")
    candidate["capabilities_blob"]["native_model"].update(
        assembly="chatgpt_assembly", features=["subscription_access", "response_continuation"])
    if not valid:
        candidate["auth_kind"] = "api_key_ref"
    response = invoke(tmp_path, data=json.dumps(candidate))
    if valid:
        assert response.returncode == 0, response.stderr
        actual = dump_state(tmp_path)
        assert any(item[0] == "openai-gpt-6.2-sol" for item in actual[0])
        assert actual[1:] == original[1:]
    else:
        assert response.returncode == 2 and diagnostic(response)["stage"] == "policy"
        assert dump_state(tmp_path) == original
    assert "fixture-account" not in response.stdout + response.stderr
