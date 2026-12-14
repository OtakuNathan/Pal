"""Database selection through the installed resident, without a provider call."""
import json
import sqlite3

import pytest

from tests.isolated_demo.developer.test_native_active_tools import _send_socket_turn
from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION, _insert_endpoint
from tests.native_service_fixture import installed_services


@pytest.mark.parametrize("provider,model,url,compact", [
    ("openai", "gpt-6.3-astra", "https://api.openai.com/v1", "openai_responses"),
    ("openrouter", "openai/unlisted", "https://openrouter.ai/api/v1", "semantic_checkpoint"),
])
def test_strategy_refresh_is_atomic(tmp_path, provider, model, url, compact):
    root = tmp_path / "private"
    endpoint = f"{provider}-{model}"

    def send(command, request):
        frame = _send_socket_turn(root / "pal.sock", command, request)[0]
        if frame["type"] == "error":
            return json.loads(frame["error_text"])[0]
        return json.loads(frame["text"])

    def configure(cache, strategy):
        caps = {**DECLARATION, "prompt_cache": cache, "compaction_strategy": strategy}
        with sqlite3.connect(root / "pal.sqlite3") as db:
            db.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?", (json.dumps(caps), endpoint))

    with installed_services(root, "http://127.0.0.1:9/v1"):
        with sqlite3.connect(root / "pal.sqlite3") as db:
            _insert_endpoint(db, url, provider)
            db.execute("UPDATE llm_endpoints SET endpoint_id=?,model_id=?,wire_shape='openai_response',"
                       "context_window=65536,thinking_levels_blob='[\"low\"]',default_thinking_level='low' "
                       "WHERE provider=?", (endpoint, model, provider))
        configure({"mode": "explicit", "enabled": True}, compact)
        published = send("/refresh_llm_endpoint", "publish")
        assert published["published"] and endpoint in published["added"], published
        entries = send("/model", "before")["entries"]
        assert endpoint in {item["endpoint"] for item in entries}

        for number, (cache, strategy, error) in enumerate([
            ({"mode": "explicit", "protocol": "anthropic_explicit"}, compact, "protocol"),
            ({"enabled": False}, "unknown_compactor", "compact"),
        ]):
            configure(cache, strategy)
            failed = send("/refresh_llm_endpoint", f"bad-{number}")
            assert not failed["published"] and failed["generation"] == published["generation"], failed
            assert failed["refused"] == endpoint and error in failed["diagnostic"]
            assert send("/model", f"after-{number}")["entries"] == entries

        configure({"enabled": False}, "semantic_checkpoint")
        replaced = send("/refresh_llm_endpoint", "replace")
        assert replaced["published"] and replaced["generation"] == published["generation"] + 1


def test_database_selects_strategy_image_before_assembly(tmp_path):
    from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _run, _seed

    build = _build()
    root = tmp_path / "private"
    caps = {**DECLARATION, "compaction_strategy": "fixture_semantic"}
    db = _seed(root, "http://127.0.0.1:9/v1", caps)

    def artifact(identity):
        return {"identity": identity, "path": str(next(build.glob(f"pal_model_{identity}.*"))),
                "revision": "strategy-test"}

    manifest = root / "deployment.json"
    manifest.write_text(json.dumps({
        "schema": "pal.native.dialogue.v4", "modules": ["memory", "checklist", "execution"],
        "shapes": [artifact("openai_completion")], "assemblies": [artifact("default_assembly")],
        "strategies": [artifact("common_strategies"), artifact("fixture_strategy")],
        "transport": {"ca": "", "direct": True},
    }))
    extra = ("--deployment", str(manifest))
    failed = _run(build / "pal-native", root, expected=1, extra=extra)
    assert failed[-1]["stage"] == "catalogue" and failed[-1]["refused"] == "fixture-offline"
    caps["native_model"] = {**caps["native_model"], "common_strategy": "fixture_strategy"}
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET capabilities_blob=?", (json.dumps(caps),))
    events = _run(build / "pal-native", root, "/refresh_llm_endpoint\n/quit\n", extra=extra)
    assert events[0]["event"] == "ready"
    assert any(e["event"] == "model_refreshed" and e["published"] for e in events)
