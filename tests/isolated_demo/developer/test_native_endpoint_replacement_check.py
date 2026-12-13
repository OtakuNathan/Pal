"""Read-only native route transition and authenticated resident history evidence."""
from __future__ import annotations

from copy import deepcopy
import json
import os
from pathlib import Path
import subprocess
import sys

from pal.memory.persistence.journal import open_resident_journal
from tests.isolated_demo.developer.test_native_bundle_deployment import compact_gate, provider, _run
from tests.isolated_demo.developer.test_native_endpoint_inspect import app, seed
from tests.isolated_demo.developer.test_native_endpoint_insert import declaration, invoke
from tests.isolated_demo.developer.test_native_endpoint_mutation import diagnostic, setup, dump_state
from tests.isolated_demo.developer.test_native_dialogue import create_identity_profile


def check(root, value, *, operation="check-replacement", first_binding=False):
    if first_binding:
        value = {"endpoint_id": value["endpoint_id"], "wire_shape": value["wire_shape"],
                 "native_model": value["capabilities_blob"]["native_model"]}
    path = root / "replacement.json"
    path.write_text(json.dumps(value, ensure_ascii=False))
    command = [str(app()), "llm", operation, "--first-binding" if first_binding else "--declaration", str(path), "--runtime-root", str(root)]
    if os.environ.get("PAL_NATIVE_ENDPOINT_REPLACEMENT_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    result = subprocess.run(command, capture_output=True, text=True, timeout=30)
    assert result.returncode != 99, result.stderr
    return result


def legacy_history_bindings(snapshot):
    import pytest
    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("independent pinned Python oracle not supplied")
    legacy = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    result = subprocess.run([sys.executable, "-c", """
import json, sys
from pal.wizard.endpoint_migration import _history_bindings
print(json.dumps(sorted(_history_bindings(json.load(sys.stdin)))))
"""], input=json.dumps(snapshot), cwd=legacy, env=dict(os.environ, PYTHONPATH=str(legacy / "src")),
                            capture_output=True, text=True, timeout=15)
    assert result.returncode == 0, result.stderr
    return set(json.loads(result.stdout))


def legacy_route_change(source, target):
    import pytest
    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("independent pinned Python oracle not supplied")
    legacy = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    result = subprocess.run([sys.executable, "-c", """
import json, sys
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.effort_updates import effort_route_changed
a, b = json.load(sys.stdin)
print(json.dumps(effort_route_changed(LLMEndpointSpec.from_value(a), LLMEndpointSpec.from_value(b))))
"""], input=json.dumps([source, target]), cwd=legacy, env=dict(os.environ, PYTHONPATH=str(legacy / "src")),
                            capture_output=True, text=True, timeout=15)
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


def test_actual_native_transition_checks_same_route_and_changed_route_without_writes(tmp_path):
    setup(tmp_path)
    source = declaration()
    inserted = invoke(tmp_path)
    assert inserted.returncode == 0, inserted.stderr
    before = dump_state(tmp_path)
    for target, changed, prior_changed in (
        ({**source, "display_name": "presentation only", "priority": 4}, False, False),
        ({**source, "base_url": source["base_url"] + "/changed"}, True, True),
        ({**source, "thinking_levels_blob": ["off"]}, True, True),
        # The independent predecessor did not yet include the explicit
        # Native replay contract in its origin. A new contract must
        # invalidate the current Native binding even if the URL is equal.
        ({**source, "capabilities_blob": {**source["capabilities_blob"],
                                         "native_model": {**source["capabilities_blob"]["native_model"], "replay_contract": "fixture:2"}}}, True, False),
    ):
        assert legacy_route_change(source, target) is prior_changed
        result = check(tmp_path, target)
        assert result.returncode == 0, result
        assert json.loads(result.stdout) == {
            "status": "observed", "route_changed": changed, "resident_history_checked": changed,
            "resident_sequence": 0, "conflicts": [], "role_history_unverified": False,
            "role_history_checked": False, "role_conflicts": [], "role_history_code": 0,
            "role_history_system": 0, "role_quiescence": "not_required", "extent": 0,
        }
        assert dump_state(tmp_path) == before
    invalid = {**source, "wire_shape": "unknown"}
    result = check(tmp_path, invalid)
    assert result.returncode == 2 and diagnostic(result)["stage"] == "policy"
    assert dump_state(tmp_path) == before
    missing = {**source, "model_id": "absent", "endpoint_id": "fixture-absent"}
    result = check(tmp_path, missing)
    assert result.returncode == 2 and diagnostic(result)["stage"] == "missing"
    assert dump_state(tmp_path) == before

    roles = tmp_path / "data/bunshin/bunshin.sqlite3"
    roles.parent.mkdir(parents=True)
    roles.touch()
    result = check(tmp_path, {**source, "base_url": source["base_url"] + "/changed"})
    assert result.returncode == 2 and json.loads(result.stdout)["role_history_unverified"] is True
    assert dump_state(tmp_path) == before and roles.read_bytes() == b""
    roles.unlink()
    roles.symlink_to(roles.parent / "unavailable.sqlite3")
    result = check(tmp_path, {**source, "base_url": source["base_url"] + "/changed"})
    assert result.returncode == 2 and json.loads(result.stdout)["role_history_unverified"] is True
    assert dump_state(tmp_path) == before and roles.is_symlink()


def test_actual_native_transition_observes_authenticated_history_and_legacy_route_evidence(tmp_path, provider):
    root = tmp_path / "runtime"
    root.mkdir()
    seed(root, empty=True)
    create_identity_profile(root / "pal.sqlite3")
    (root / "config.toml").write_text("[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n[llm]\nrequest_timeout_seconds=3\n")
    url, requests = provider
    source = {**declaration(), "base_url": url, "credential_ref": "PAL_SYNTHETIC_HOST_KEY"}
    source["capabilities_blob"]["replay_endpoint_aliases"] = {"fixture-alias": "0" * 64}
    inserted = invoke(root, data=json.dumps(source))
    assert inserted.returncode == 0, inserted.stderr
    first = _run(app(), root, "/model fixture-new off\n/confirm\nprivate question\n/quit\n")
    assert first[3]["text"] == "answer 1"
    original = open_resident_journal(root, read_only=True).read()
    before = (root / "pal.sqlite3").read_bytes()
    changed = {**source, "base_url": source["base_url"] + "/different"}
    result = check(root, changed)
    # Opening a real turn now persists the strategy pin, including at off.
    assert "fixture-new" in legacy_history_bindings(original)
    assert result.returncode == 2 and json.loads(result.stdout)["resident_sequence"] == original["sequence"], result
    assert json.loads(result.stdout)["conflicts"] == ["fixture-new"]
    from tests.isolated_demo.developer.test_native_public_launch import public_configuration
    public = public_configuration(app(), "llm", "check-replacement", "--declaration", root / "replacement.json",
                                  "--runtime-root", root)
    assert public.returncode == 2 and json.loads(public.stdout) == json.loads(result.stdout)
    # Isolate the remaining sources of evidence using a pre-pin checkpoint.
    unpinned = deepcopy(original)
    del unpinned["modules"]["memory"]["payload"]["l1_turns"][0]["metadata"]["pal_effort_pin"]
    assert not legacy_history_bindings(unpinned)
    removed_alias = deepcopy(source)
    del removed_alias["capabilities_blob"]["replay_endpoint_aliases"]

    for kind in ("opaque", "effort_pin", "effort_marker", "unrelated", "alias"):
        snapshot = deepcopy(unpinned)
        turn = snapshot["modules"]["memory"]["payload"]["l1_turns"][0]
        assistant = next(message for message in turn["messages"] if message["role"] == "assistant")
        if kind in {"opaque", "unrelated", "alias"}:
            endpoint = {"opaque": "fixture-new", "unrelated": "fixture-other", "alias": "fixture-alias"}[kind]
            assistant["replay"] = {
                "wire_shape": "openai_completion", "endpoint_id": endpoint,
                "model_id": "new", "payload": {"reasoning_content": "private reasoning marker"}, "source_payload": None,
            }
        elif kind == "effort_pin":
            turn["metadata"]["pal_effort_pin"] = {"endpoint_id": "fixture-new"}
        else:
            assistant["metadata"]["pal_effort_update"] = {"endpoint_id": "fixture-new"}
        journal = open_resident_journal(root)
        journal.read()
        assert journal.save(snapshot, rebase=True)
        journal.close()
        retained = open_resident_journal(root, read_only=True).read()
        bindings = legacy_history_bindings(retained)
        expected = sorted(bindings & {"fixture-new", "fixture-alias"})
        result = check(root, changed)
        assert result.returncode == (2 if expected else 0), result
        report = json.loads(result.stdout)
        assert report["conflicts"] == expected and report["resident_sequence"] == retained["sequence"]
        assert report["route_changed"] is True and report["resident_history_checked"] is True
        if expected:
            refused = check(root, changed, operation="replace")
            assert refused.returncode == 2 and json.loads(refused.stdout)["conflicts"] == expected
        assert "private reasoning marker" not in result.stdout + result.stderr
        alias_check = check(root, removed_alias)
        alias_expected = sorted(bindings & {"fixture-alias"})
        assert alias_check.returncode == (2 if alias_expected else 0), alias_check
        assert json.loads(alias_check.stdout)["conflicts"] == alias_expected
        assert open_resident_journal(root, read_only=True).read() == retained
        assert (root / "pal.sqlite3").read_bytes() == before

    malformed = deepcopy(original)
    malformed["modules"]["memory"]["schema_version"] = "999"
    journal = open_resident_journal(root)
    journal.read()
    assert journal.save(malformed, rebase=True)
    journal.close()
    retained = open_resident_journal(root, read_only=True).read()
    failure = check(root, changed)
    assert failure.returncode == 2 and diagnostic(failure)["stage"] == "resident_history"
    failure = check(root, changed, operation="replace")
    assert failure.returncode == 2 and diagnostic(failure)["stage"] == "resident_history"
    assert open_resident_journal(root, read_only=True).read() == retained
    assert (root / "pal.sqlite3").read_bytes() == before
    assert len(requests) == 1

    # Restore the pre-pin ordinary-text history (no affected route
    # evidence), shrink the effort set under the actual replacement
    # transaction, and restart the existing Native resident.
    journal = open_resident_journal(root)
    journal.read()
    assert journal.save(unpinned, rebase=True)
    journal.close()
    previous = open_resident_journal(root, read_only=True).read()
    replacement = check(root, {**source, "thinking_levels_blob": ["off"]}, operation="replace")
    assert replacement.returncode == 0, replacement
    assert open_resident_journal(root, read_only=True).read() == previous
    resumed = _run(app(), root, "second private question\n/quit\n")
    assert resumed[0]["restored"] and resumed[0]["checkpoint"] == previous["sequence"]
    assert resumed[1]["text"] == "answer 2" and len(requests) == 2


def test_first_binding_checks_primary_and_alias_against_authenticated_history(tmp_path, provider):
    import sqlite3
    from contextlib import closing

    root = tmp_path / "runtime"
    root.mkdir()
    seed(root, empty=True)
    database = root / "pal.sqlite3"
    create_identity_profile(database)
    (root / "config.toml").write_text("[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n")
    url, requests = provider
    target = {**declaration(), "base_url": url, "credential_ref": "PAL_SYNTHETIC_HOST_KEY"}
    target["capabilities_blob"]["replay_endpoint_aliases"] = {"fixture-alias": "0" * 64}
    assert invoke(root, data=json.dumps(target)).returncode == 0
    first = _run(app(), root, "/model fixture-new off\n/confirm\nprivate question\n/quit\n")
    assert first[3]["text"] == "answer 1"
    original = open_resident_journal(root, read_only=True).read()
    # Retain the real checkpoint while recreating the predecessor's unbound row.
    legacy = dict(target["capabilities_blob"])
    del legacy["native_model"]
    with closing(sqlite3.connect(database)) as db, db:
        db.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?",
                   (json.dumps(legacy), target["endpoint_id"]))
    before = database.read_bytes()
    for endpoint in ("fixture-new", "fixture-alias"):
        snapshot = deepcopy(original)
        turn = snapshot["modules"]["memory"]["payload"]["l1_turns"][0]
        turn["metadata"]["pal_effort_pin"] = {"endpoint_id": endpoint}
        journal = open_resident_journal(root)
        journal.read()
        assert journal.save(snapshot, rebase=True)
        journal.close()
        retained = open_resident_journal(root, read_only=True).read()
        for op in ("check-replacement", "replace"):
            for narrow in (False, True):
                result = check(root, target, operation=op, first_binding=narrow)
                assert result.returncode == 2, result
                report = json.loads(result.stdout)
                assert report["conflicts"] == [endpoint] and report["extent"] == 0
                assert database.read_bytes() == before
                assert open_resident_journal(root, read_only=True).read() == retained
    assert len(requests) == 1
