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
from tests.isolated_demo.developer.test_native_bundle_deployment import provider, _run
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


def invoke(root, *, data=None, path=None):
    if path is None:
        path = root / "declaration.json"
        path.write_text(json.dumps(declaration(), ensure_ascii=False) if data is None else data)
    command = [str(app()), "llm", "add", "--declaration", str(path), "--runtime-root", str(root)]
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
                                  "wrong_shape", "abort", "rollback", "ignore", "other_write", "rewrite",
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
        "wrong_shape": "endpoint", "abort": "endpoint", "rollback": "endpoint", "ignore": "endpoint",
        "other_write": "verify", "rewrite": "verify", "held_lease": "root_lock", "marker": "endpoint_migration",
    }.get(case, "input")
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
