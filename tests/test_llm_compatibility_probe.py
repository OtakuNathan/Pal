import json
import sqlite3
from contextlib import closing
from pathlib import Path

import httpx
import pytest

from pal.llm import compatibility_probe as probe
from pal.llm.cli import run_llm_cli
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
from pal.main import _build_parser


@pytest.fixture
def runtime(tmp_path, monkeypatch):
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
        db.execute("""CREATE TABLE llm_endpoints (
            endpoint_id, provider, model_id, wire_shape, transport, base_url, auth_kind,
            credential_ref, capabilities_blob, thinking_levels_blob, supports_tools, created_at, enabled)""")
        for name, provider in (("a", "openai"), ("b", "openrouter")):
            store.set_secret(SecretRef(name), "secret-" + name)
            db.execute("INSERT INTO llm_endpoints VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)",
                       (name, provider, name, "openai_response", "http", probe.BASES[provider],
                        "api_key_ref", name + ":api-key", "{}", '["low"]', 1, 0, 1))

    def unexpected(*args, **kwargs):
        pytest.fail("unexpected network request")

    monkeypatch.setattr(httpx.Client, "send", unexpected)
    return tmp_path


def cli(root: Path, *args, reverse=False):
    a, b = ("b", "a") if reverse else ("a", "b")
    parsed = _build_parser().parse_args(["llm", "probe-compatibility", "--runtime-root", str(root),
                                        "--from", a, "--to", b, *args])
    return run_llm_cli(parsed)


def test_preview_and_declarations(runtime, capsys):
    assert cli(runtime) == 0
    report = json.loads(capsys.readouterr().out)
    assert report["mode"] == "preview" and "9 requests" in report["warning"]
    assert not report["changes_switch_policy"] and report["effective_on"] is None
    assert not (runtime / "data").exists()
    assert cli(runtime, "--declare", "supported", "--evidence", "user") == 2
    assert cli(runtime, "--capability", "history", "--declare", "supported", "--evidence", "provider") == 0
    saved = json.loads(capsys.readouterr().out)
    assert saved["changes_switch_policy"] and saved["effective_on"] == "next_catalogue_publication"

    def history(**kwargs):
        assert cli(runtime, **kwargs) == 0
        return json.loads(capsys.readouterr().out)["results"]["history"]

    assert history()["evidence"] == "provider"
    assert history(reverse=True)["status"] == "unknown"
    with closing(sqlite3.connect(runtime / "pal.sqlite3")) as db, db:
        db.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?", (json.dumps({"new": True}), "b"))
    assert history()["status"] == "unknown"
    with pytest.raises(SystemExit):
        cli(runtime, "--accept")


def emulate(monkeypatch, failure=None):
    requests = []
    ticket = None

    def send(self, request, **kwargs):
        nonlocal ticket
        body = json.loads(request.content)
        model = body["model"]
        items = body["input"]
        assert request.headers["authorization"] == "Bearer secret-" + model
        assert request.url.host == ("api.openai.com" if model == "a" else "openrouter.ai")
        requests.append(body)
        if request.url.path.endswith("/compact"):
            ticket = items[1]["content"].split()[-1]
            output = [{"type": "compaction", "encrypted_content": "opaque"}]
            if failure == "visible":
                output.append(items[1])
        elif "tools" in body:
            output = [{"type": "function_call", "call_id": "call_1", "arguments": "{}", "name": "get_ticket"}]
        elif "include" in body:
            output = [{"type": "reasoning", "encrypted_content": "opaque"}]
        else:
            assert body["store"] is False
            assert body["max_output_tokens"] == 512
            if failure == model:
                return httpx.Response(400, json={"error": {"code": "invalid_encrypted_content", "message": "sensitive"}})
            if failure == "timeout":
                raise httpx.ReadTimeout("sensitive")
            if items[0].get("type") != "compaction":
                ticket = items[-2].get("output") or items[-2]["content"].split()[-1]
            output = [{"type": "message", "role": "assistant", "content": [
                {"type": "output_text", "text": "wrong" if failure == "mismatch" else ticket}]}]
        return httpx.Response(200, json={"model": model, "status": "completed", "output": output})

    monkeypatch.setattr(httpx.Client, "send", send)
    return requests


def test_all_probes(runtime, capsys, monkeypatch):
    requests = emulate(monkeypatch)
    assert cli(runtime, "--accept-cost") == 0
    out, err = capsys.readouterr()
    assert "charges" in err and len(requests) == 9
    report = json.loads(out)
    for index, name in enumerate(probe.CAPABILITIES):
        assert report["results"][name]["status"] == "supported"
        source, control, target = requests[index*3:index*3+3]
        assert control["input"] == target["input"]
        assert [r["model"] for r in (source, control, target)] == ["a", "a", "b"]
    raw = (runtime / "data/llm/compatibility.sqlite3").read_bytes()
    for marker in (b"opaque", b"TEST", b"secret-a", b"secret-b"):
        assert marker not in raw and marker not in out.encode()


@pytest.mark.parametrize("failure,status,count", [
    ("a", "unknown", 2), ("b", "unsupported", 3), ("timeout", "unknown", 2),
    ("visible", "unknown", 1), ("mismatch", "unknown", 2),
])
def test_invalid_or_ambiguous_replay(runtime, capsys, monkeypatch, failure, status, count):
    requests = emulate(monkeypatch, failure)
    args = ("--capability", "compaction")
    assert cli(runtime, *args, "--declare", "supported", "--evidence", "user") == 0
    capsys.readouterr()
    assert cli(runtime, *args, "--accept-cost") == int(status == "unknown")
    assert len(requests) == count
    out, err = capsys.readouterr()
    assert "sensitive" not in out + err
    assert cli(runtime, *args) == 0
    result = json.loads(capsys.readouterr().out)["results"]["compaction"]
    assert result["status"] == status and result["evidence"] == "probe"


def test_stop_does_not_report_prior_evidence_as_a_live_result(runtime, capsys, monkeypatch):
    assert cli(runtime, "--capability", "compaction", "--declare", "supported", "--evidence", "user") == 0
    capsys.readouterr()
    calls = emulate(monkeypatch, "timeout")
    assert cli(runtime, "--accept-cost") == 1
    report = json.loads(capsys.readouterr().out)
    assert len(calls) == 2
    assert report["updated"] == ["history"]
    assert report["skipped"] == ["reasoning", "compaction"]
    assert "compaction" not in report["results"]
    assert cli(runtime) == 0
    assert json.loads(capsys.readouterr().out)["results"]["compaction"]["evidence"] == "user"


def test_route_change_during_probe_refuses_publication(runtime, capsys, monkeypatch):
    emulate(monkeypatch)
    send = httpx.Client.send

    def changing_route(self, request, **kwargs):
        if request.url.host == "openrouter.ai":
            with closing(sqlite3.connect(runtime / "pal.sqlite3")) as db, db:
                db.execute("UPDATE llm_endpoints SET model_id='different' WHERE endpoint_id='b'")
        return send(self, request, **kwargs)

    monkeypatch.setattr(httpx.Client, "send", changing_route)
    assert cli(runtime, "--capability", "history", "--accept-cost") == 2
    assert "endpoint changed" in capsys.readouterr().err
    assert not (runtime / "data").exists()


def test_wrong_route_never_receives_a_key(runtime, capsys):
    with closing(sqlite3.connect(runtime / "pal.sqlite3")) as db, db:
        db.execute("UPDATE llm_endpoints SET base_url='https://example.invalid/v1' WHERE endpoint_id='b'")
    assert cli(runtime, "--accept-cost") == 2
    assert "requires OpenAI" in capsys.readouterr().err


def test_imported_cache_sample_stays_separate_from_replay(runtime, capsys, monkeypatch):
    sample = {"observed_on": "2026-12-29", "target_first_read": 0, "target_repeat_read": 3983}
    pair = probe.endpoints(runtime, "a", "b")
    probe.evidence(runtime / "data/llm/compatibility.sqlite3", pair, {"cache_observation": sample})
    emulate(monkeypatch)
    assert cli(runtime, "--accept-cost", "--capability", "history") == 0
    report = json.loads(capsys.readouterr().out)
    assert report["prior_cache_observation"] == sample
    assert report["updated"] == ["history"]
    assert set(report["results"]) == {"history"}
    assert cli(runtime, reverse=True) == 0
    assert "prior_cache_observation" not in json.loads(capsys.readouterr().out)
