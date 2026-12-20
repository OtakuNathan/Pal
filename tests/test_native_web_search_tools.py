"""The web search module's tools on the native tool facet: an external read, settled by its record, on a loopback search runtime."""
from __future__ import annotations

from tests import native_facet_calls as fixture_calls
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import threading

import pytest

from pal.execution import native_tool_facet as facet
from pal.foundation import PalV2Database
from pal.llm.models import PalRuntimeSettingModel
from pal.web_search.models import WebSearchProviderModel
from pal.web_search.repository import WebSearchProviderRepository
from tests.test_native_live_bridge import native_module  # noqa: F401


FIXTURE_MODULE = "tests.isolated_demo.developer.web_search_facet_fixture"
WEB_SEARCH_ALIASES = ["inspect_web_search", "search_web"]
DECLARED_NEXT_STEPS = "A failed call has already exhausted configured fallback providers."


class _Loopback(BaseHTTPRequestHandler):
    def do_GET(self):  # noqa: N802 - the stdlib's own signature
        body = json.dumps({
            "Heading": "deploy",
            "AbstractText": "Deploy checks run before a release.",
            "AbstractURL": "https://example.invalid/abstract",
            "RelatedTopics": [
                {"Text": "Run the checks - every result read.", "FirstURL": "https://example.invalid/one"},
                {"Text": "Read the results - nothing skipped.", "FirstURL": "https://example.invalid/two"},
            ],
        }).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format: str, *args: object) -> None:  # noqa: A002 - the stdlib's own signature
        return


@pytest.fixture
def loopback():
    server = HTTPServer(("127.0.0.1", 0), _Loopback)
    thread = threading.Thread(target=server.serve_forever, name="web-search-loopback", daemon=True)
    thread.start()
    try:
        yield f"http://127.0.0.1:{server.server_address[1]}/"
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
    return server


def _root(path: Path, *, table: bool = True) -> Path:
    path.mkdir(parents=True, exist_ok=True)
    if table:
        database = PalV2Database(path / "pal.sqlite3")
        database.initialize((WebSearchProviderModel, PalRuntimeSettingModel))
        try:
            WebSearchProviderRepository().upsert(provider_id="fixture", provider_kind="duckduckgo_search", display_name="Fixture", enabled=True, priority=0)
        finally:
            database.close()
    (path / "config").mkdir()
    (path / "config" / "native_tool_providers.json").write_text(json.dumps({"modules": [FIXTURE_MODULE]}), encoding="utf-8")
    return path


def _invoke(root: Path, tool: dict, arguments: dict):
    mode = "indirect" if tool["mode"] == "indirect" else "direct"
    return fixture_calls.invoke_tool_facet(
        str(root), ("turn-1", f"call-{tool['alias']}", tool["alias"], tool["canonical"], json.dumps(arguments), mode, 0, 0, 1),
    )


def test_web_search_runs_through_the_facet_session(native_module, tmp_path, loopback, monkeypatch):
    monkeypatch.setenv("PAL_WEB_SEARCH_FIXTURE_URL", loopback)
    root = _root(tmp_path / "runtime")
    try:
        assert facet.open_tool_facet(str(root)) == 0
        tools = {tool["alias"]: tool for tool in json.loads(facet.describe_tool_facet(str(root)))["tools"]}
        assert sorted(tools) == WEB_SEARCH_ALIASES
        assert tools["search_web"]["mode"] == "direct" and tools["inspect_web_search"]["mode"] == "indirect"
        assert sorted(facet._SESSIONS[facet._canonical_root(str(root))].search_records) == WEB_SEARCH_ALIASES  # noqa: SLF001

        state = _invoke(root, tools["inspect_web_search"], {})
        assert state[0:3] == (True, True, "ok") and state[5] == "builtin:web_search"
        shown = json.loads(state[4])
        assert shown["effective_active_provider_id"] == "fixture" and shown["mounted"] is True

        found = _invoke(root, tools["search_web"], {"query": "deploy checks"})
        assert found[0:3] == (True, True, "ok") and found[11] is None and found[12] == ()
        results = json.loads(found[4])
        # The module's own runtime and fallback order read the loopback's DuckDuckGo-shaped answer.
        assert (results["configured_provider_id"], results["effective_provider_id"], results["fallback_used"]) == ("fixture", "fixture", False)
        assert [item["url"] for item in results["items"]] == ["https://example.invalid/abstract", "https://example.invalid/one", "https://example.invalid/two"]
        assert "Web search results" in found[3] and "Deploy checks run before a release." in found[3]

        # An empty query is refused by the module itself, as its declaration says.
        empty = _invoke(root, tools["search_web"], {"query": "  "})
        assert empty[1] is False and empty[2] == "error" and "query is required" in empty[3]
        assert "Supply a non-empty search query." in empty[3] and DECLARED_NEXT_STEPS not in empty[3]
        assert facet.close_tool_facet(str(root)) == 0
    finally:
        facet.close_tool_facet(str(root))


def test_a_failed_search_is_a_settled_failure_with_the_provider_guidance(native_module, tmp_path, monkeypatch):
    # A provider runtime nobody answers: the module's own timeouts and fallback order report it, as a failure.
    monkeypatch.setenv("PAL_WEB_SEARCH_FIXTURE_URL", "http://127.0.0.1:9/")
    root = _root(tmp_path / "dead")
    try:
        assert facet.open_tool_facet(str(root)) == 0
        tools = {tool["alias"]: tool for tool in json.loads(facet.describe_tool_facet(str(root)))["tools"]}
        failed = _invoke(root, tools["search_web"], {"query": "deploy checks"})
        assert failed[0:3] == (True, False, "error") and failed[11] is None and failed[12] == ()
        # The module's own error result, kept whole: its code, the query, and the reason it recorded.
        shown = json.loads(failed[4])
        assert shown["error_code"] == "web_search_failed" and shown["query"] == "deploy checks"
        assert "Connection refused" in shown["error"]
        # The cause and recovery path are specific to the failing provider.
        assert failed[3].startswith("web search failed:\n") and DECLARED_NEXT_STEPS not in failed[3]
        assert failed[3].count("Check inspect_web_search for provider availability") == 1
        assert facet.close_tool_facet(str(root)) == 0
    finally:
        facet.close_tool_facet(str(root))


def test_a_root_without_a_readable_web_search_table_refuses_the_provider_before_registering(native_module, tmp_path, monkeypatch):
    monkeypatch.setenv("PAL_WEB_SEARCH_FIXTURE_URL", "http://127.0.0.1:9/")
    root = _root(tmp_path / "runtime", table=False)
    assert facet.open_tool_facet(str(root)) == 1
    assert facet._SESSIONS == {}  # noqa: SLF001
    assert facet.close_tool_facet(str(root)) == 0


def test_provider_and_selected_setting_belong_to_the_mounted_root(tmp_path, monkeypatch):
    from pal.llm.repository import RuntimeSettingRepository
    from pal.web_search.contracts import ACTIVE_WEB_SEARCH_PROVIDER_SETTING_KEY

    monkeypatch.setenv("PAL_WEB_SEARCH_FIXTURE_URL", "http://127.0.0.1:9/")
    roots = []
    try:
        for name in ("one", "two#1?test"):
            root = _root(tmp_path / name)
            db = PalV2Database(root / "pal.sqlite3")
            db.initialize((WebSearchProviderModel, PalRuntimeSettingModel))
            try:
                WebSearchProviderRepository().upsert(
                    provider_id=name, provider_kind="duckduckgo_search", display_name=name, enabled=True, priority=1,
                )
                RuntimeSettingRepository().set(ACTIVE_WEB_SEARCH_PROVIDER_SETTING_KEY, name)
            finally:
                db.close()
            assert facet.open_tool_facet(str(root)) == 0
            roots.append(root)
        for root in roots:
            tools = json.loads(facet.describe_tool_facet(str(root)))["tools"]
            inspect = next(tool for tool in tools if tool["alias"] == "inspect_web_search")
            state = _invoke(root, inspect, {})
            assert state[1] and json.loads(state[4])["effective_active_provider_id"] == root.name
    finally:
        for root in reversed(roots):
            assert facet.close_tool_facet(str(root)) == 0
