from __future__ import annotations
from tests.core_factory import build_core

import json
import sqlite3
import time
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import pytest

from tests.legacy_host.runtime import PalCore
from pal.execution import register_with_core as register_execution_with_core
from pal.execution.tool_semantics import EffectKind, InvocationMode, RetryPolicy
from pal.shared.tool_protocol import new_tool_call
from pal.web_fetch import BrowserServiceError, WebFetchService, browser_session_key, register_with_core
from pal.web_fetch.browser_service import (
    PLAYWRIGHT_CLI_VERSION,
    PROFILE_MAX_BYTES,
    PROFILE_RETENTION_SECONDS,
    _PlaywrightCliWorker,
    _cli_args,
)
from pal.web_fetch.schema import migrate_web_fetch_schema


class _FakeManager:
    runtime_root = Path("/tmp/pal-browser-test")

    def execute(self, **kwargs):
        return {"action": kwargs["action"]}

    def health(self):
        return {"healthy": True, "service_running": False, "reason": "idle"}

    def stop_sync(self) -> None:
        return None

    async def shutdown_async(self) -> None:
        return None


def test_public_browser_surface_is_single_backend_and_discovery_first() -> None:
    core = build_core()
    register_execution_with_core(core.context)
    core.publish_module_capabilities("execution")
    register_with_core(core.context, WebFetchService(browser_manager=_FakeManager()))  # type: ignore[arg-type]
    core.publish_module_capabilities("web_fetch")

    contracts = core._build_llm_tool_contracts()
    direct = {item["function"]["name"] for item in contracts}
    browser_aliases = {descriptor.aliases[0] for descriptor in core.context.capability_registry.descriptors.values() if descriptor.module_id == "web_fetch"}
    assert direct & browser_aliases == {"read_browser_page"}
    navigate = next(item["function"] for item in contracts if item["function"]["name"] == "read_browser_page")
    record = core.context.execution_runtime.registry_generation.record_for_alias("read_browser_page")
    hints = {hint.name for hint in record.next_tool_signatures}
    for name in ("capture_browser_snapshot", "find_browser_text", "inspect_browser_status", "manage_browser_extension"):
        assert name not in navigate["description"]
    assert hints == {"capture_browser_snapshot", "find_browser_text"}
    assert "separate read is unnecessary" in navigate["description"]

    assert "text_file" in navigate["description"]
    assert "click_browser_target" not in direct
    assert "capture_browser_screenshot" not in direct

    descriptors = core.context.capability_registry.descriptors
    assert all(name in descriptors for name in ("click_browser_target", "capture_browser_screenshot", "manage_browser_session"))
    assert descriptors["read_browser_page"].InputModel.__module__ == "pal.web_fetch.tool_models"
    assert not any(name.startswith("web_fetch_provider_") for name in descriptors)
    assert not {"read_web", "inspect_web_layout", "screenshot_web"} & set(descriptors)
    for query, expected in (("browser open url", "read_browser_page"),
                            ("find browser text", "find_browser_text"),
                            ("check browser state", "inspect_browser_status")):
        found = core.context.execution_runtime.execute_tool(
            new_tool_call(name="search_tools", args={"query": query})
        )
        assert [hit["alias"] for hit in found.structured["hits"]] == [expected]
    assert descriptors["click_browser_target"].execution.invocation_mode == InvocationMode.INDIRECT
    assert descriptors["click_browser_target"].execution.effect_kind == EffectKind.EXTERNAL_WRITE
    assert descriptors["click_browser_target"].execution.retry_policy == RetryPolicy.RECONCILE_FIRST
    assert len(browser_aliases) == 23
    for retired in ("navigate_browser", "fetch_browser_url", "inspect_browser_extensions", "clear_browser_cache", "close_browser", "reset_browser"):
        assert retired not in descriptors
    assert descriptors["capture_browser_screenshot"].execution.effect_kind == EffectKind.LOCAL_WRITE


def test_session_keys_are_stable_non_reversible_and_require_a_lifetime() -> None:
    assert browser_session_key("conversation-1") == browser_session_key("conversation-1")
    assert browser_session_key("conversation-1") != browser_session_key("conversation-2")
    assert len(browser_session_key("conversation-1")) == 64
    with pytest.raises(ValueError, match="execution lifetime"):
        browser_session_key("")


@pytest.mark.parametrize("action", ["navigate", "read"])
def test_navigation_reads_content_once_and_honors_link_budget(tmp_path, action):
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    calls = []

    def run(record, argv, **kwargs):
        calls.append(argv)
        return json.dumps({"text": "x" * 1100, "links": [{"href": "https://example.com"}]}) if argv[0] == "eval" else ""

    worker._run = run
    record = SimpleNamespace(key="a" * 64)
    result = worker._dispatch_action(record, action=action, args={"url": "https://example.com", "max_chars": 1000, "max_links": 0}, timeout_ms=1000)
    assert [call[0] for call in calls] == ["goto", "eval"]
    assert result["navigation_completed"] is True
    assert len(result["document"]["text"]) == 1000
    assert result["document"]["text_truncated"] is True
    assert result["document"]["_full_text"] == "x" * 1100
    assert result["document"]["links"] == []
    assert '"maxLinks": 0' in calls[-1][1]


def test_navigation_text_failure_recovers_without_second_navigation(tmp_path):
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    calls = []

    def run(record, argv, **kwargs):
        calls.append(argv[0])
        if argv[0] == "eval":
            raise BrowserServiceError("text unavailable", code="cli_command_failed")
        return ""

    worker._run = run
    record = SimpleNamespace(key="a" * 64)
    result = worker._dispatch_action(record, action="navigate", args={"url": "https://example.com"}, timeout_ms=1000)
    assert result["navigation_completed"] is True
    assert result["content_status"] == "unavailable"
    assert "without url" in result["next_step"]
    worker._run = lambda record, argv, **kwargs: calls.append(argv[0]) or '{"text":"recovered"}'
    reread = worker._dispatch_action(record, action="read", args={}, timeout_ms=1000)
    assert reread["document"]["text"] == "recovered"
    assert calls == ["goto", "eval", "eval"]


def test_user_positionals_are_separated_from_cli_options() -> None:
    assert _cli_args("fill", "e7", "--submit", options=["--submit"]) == [
        "fill",
        "--submit",
        "--",
        "e7",
        "--submit",
    ]


@pytest.mark.parametrize("operation,index", [("close", -1), ("select", -1), ("select", None)])
def test_invalid_tab_target_never_dispatches(tmp_path, operation, index):
    from pal.web_fetch.tool_models import BrowserTabsInput
    from pydantic import ValidationError
    if index is not None:
        with pytest.raises(ValidationError):
            BrowserTabsInput(operation=operation, index=index)
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    calls = []
    worker._run_write = lambda *args, **kwargs: calls.append(args)
    with pytest.raises(BrowserServiceError, match="nonnegative index"):
        worker._dispatch_action(None, action="tabs", args={"operation": operation, "index": index}, timeout_ms=1000)
    assert calls == []


def test_close_current_tab_and_select_exact_index(tmp_path):
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    calls = []
    worker._run_write = lambda record, argv, **kwargs: calls.append(argv) or "ok"
    worker._dispatch_action(None, action="tabs", args={"operation": "close"}, timeout_ms=1000)
    worker._dispatch_action(None, action="tabs", args={"operation": "select", "index": 2}, timeout_ms=1000)
    assert calls == [["tab-close"], ["tab-select", "--", "2"]]


def test_missing_cli_reports_installing_without_http_fallback(tmp_path: Path) -> None:
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    scheduled = []
    worker._node_major_cached = None
    worker._cli_version_cached = ""
    worker._schedule_install = lambda **kwargs: scheduled.append(kwargs)  # type: ignore[method-assign]

    with pytest.raises(BrowserServiceError) as captured:
        worker.execute(
            session_key="a" * 64,
            action="read",
            args={"url": "https://example.com"},
            persistent=True,
            timeout_ms=1000,
        )

    assert captured.value.code == "dependency_installing"
    assert captured.value.curl_applicable is True
    assert scheduled == [{"reason": "CLI missing or wrong version"}]
    assert not hasattr(worker, "providers")


def test_navigation_failures_offer_main_pal_curl_but_invalid_urls_do_not(
    tmp_path: Path,
) -> None:
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    worker.paths.cli.parent.mkdir(parents=True, exist_ok=True)
    worker.paths.cli.touch()
    worker._node_major_cached = 24
    worker._cli_version_cached = PLAYWRIGHT_CLI_VERSION

    worker._execute_ready = lambda **kwargs: (_ for _ in ()).throw(  # type: ignore[method-assign]
        BrowserServiceError("navigation failed", code="cli_command_failed")
    )
    with pytest.raises(BrowserServiceError) as captured:
        worker.execute(
            session_key="b" * 64,
            action="navigate",
            args={"url": "https://example.com"},
            persistent=True,
            timeout_ms=1000,
        )
    assert captured.value.curl_applicable is True

    worker._execute_ready = (  # type: ignore[method-assign]
        lambda **kwargs: (_ for _ in ()).throw(ValueError("bad URL"))
    )
    with pytest.raises(BrowserServiceError) as captured:
        worker.execute(
            session_key="b" * 64,
            action="navigate",
            args={"url": "not-a-url"},
            persistent=True,
            timeout_ms=1000,
        )
    assert captured.value.code == "invalid_arguments"
    assert captured.value.curl_applicable is False


def test_worker_config_is_pinned_bounded_and_has_no_recording_surface(tmp_path: Path) -> None:
    with patch.dict(
        "os.environ",
        {
            "https_proxy": "",
            "http_proxy": "",
            "HTTPS_PROXY": "http://proxy.test:8080",
            "NO_PROXY": "localhost,.cn",
            "no_proxy": "",
        },
        clear=False,
    ):
        worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)

    config = json.loads(worker.paths.config.read_text(encoding="utf-8"))
    assert PLAYWRIGHT_CLI_VERSION == "0.1.19"
    assert config["browser"]["launchOptions"]["proxy"] == {
        "server": "http://proxy.test:8080",
        "bypass": "localhost,.cn",
    }
    assert config["allowUnrestrictedFileAccess"] is False
    assert config["codegen"] == "none"
    assert "saveTrace" not in config
    assert "saveVideo" not in config
    assert "outputMaxSize" not in config


def test_profile_pruning_removes_expired_and_lru_inactive_only(tmp_path: Path) -> None:
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    old_key, recent_key, active_key = "1" * 64, "2" * 64, "3" * 64
    now = time.time()
    for key, last_used in (
        (old_key, now - PROFILE_RETENTION_SECONDS - 10),
        (recent_key, now - 5),
        (active_key, now - PROFILE_RETENTION_SECONDS - 10),
    ):
        profile = worker.paths.profiles / key
        profile.mkdir(parents=True)
        (profile / "payload").write_bytes(b"x" * 16)
        (profile / "session.json").write_text(
            json.dumps({"last_used_at": last_used}), encoding="utf-8"
        )

    worker._prune_profiles(exclude={active_key})

    assert not (worker.paths.profiles / old_key).exists()
    assert (worker.paths.profiles / recent_key).exists()
    assert (worker.paths.profiles / active_key).exists()
    assert PROFILE_MAX_BYTES == 2 * 1024 * 1024 * 1024


def test_profile_pruning_enforces_lru_byte_cap(tmp_path: Path) -> None:
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    oldest_key, newest_key = "4" * 64, "5" * 64
    now = time.time()
    for key, last_used in ((oldest_key, now - 20), (newest_key, now - 10)):
        profile = worker.paths.profiles / key
        profile.mkdir(parents=True)
        (profile / "payload").write_bytes(b"x" * 64)
        (profile / "session.json").write_text(
            json.dumps({"last_used_at": last_used}), encoding="utf-8"
        )

    oldest = worker.paths.profiles / oldest_key
    total = sum(
        item.stat().st_size
        for item in worker.paths.profiles.rglob("*")
        if item.is_file()
    )
    oldest_size = sum(
        item.stat().st_size for item in oldest.rglob("*") if item.is_file()
    )
    # Runtime lifecycle tests may replace this plugin module after collection.
    # Patch the globals used by this worker, not a newly imported generation.
    with patch.dict(
        worker._prune_profiles.__func__.__globals__,
        {"PROFILE_MAX_BYTES": total - oldest_size},
    ):
        worker._prune_profiles()

    assert not oldest.exists()
    assert (worker.paths.profiles / newest_key).exists()


def test_legacy_provider_schema_is_archived_then_removed(tmp_path: Path) -> None:
    db_path = tmp_path / "pal.sqlite3"
    database = sqlite3.connect(db_path)
    database.executescript(
        """
        CREATE TABLE web_fetch_providers (
            provider_id TEXT PRIMARY KEY,
            provider_kind TEXT,
            settings_blob TEXT
        );
        CREATE TABLE pal_runtime_settings (
            setting_key TEXT PRIMARY KEY,
            setting_value TEXT
        );
        INSERT INTO web_fetch_providers VALUES
            ('playwright_fetch_default', 'playwright_fetch', '{}'),
            ('custom_fetch', 'custom', '{"mode":"custom"}');
        INSERT INTO pal_runtime_settings VALUES
            ('active_web_fetch_provider_id', 'custom_fetch'),
            ('active_web_search_provider_id', 'brave_search_default');
        """
    )
    database.commit()
    database.close()

    result = migrate_web_fetch_schema(db_path)

    assert result.status == "migrated"
    assert result.removed_rows == 2
    assert result.archived_rows == 1
    archive = Path(result.archive_path)
    assert archive.stat().st_mode & 0o777 == 0o600
    assert json.loads(archive.read_text(encoding="utf-8"))["providers"][0]["provider_id"] == "custom_fetch"
    database = sqlite3.connect(db_path)
    assert database.execute(
        "SELECT 1 FROM sqlite_master WHERE type='table' AND name='web_fetch_providers'"
    ).fetchone() is None
    assert database.execute(
        "SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_web_fetch_provider_id'"
    ).fetchone() is None
    assert database.execute(
        "SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_web_search_provider_id'"
    ).fetchone()[0] == "brave_search_default"
    database.close()


@pytest.mark.parametrize("action", ["navigate", "read"])
def test_explicit_url_skips_unreachable_saved_page(tmp_path: Path, action: str) -> None:
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    key = "c" * 64
    calls = []
    saved_url = "https://unreachable.invalid/old"
    target_url = "https://example.com/new"
    worker._read_profile_meta = lambda _: {"last_url": saved_url}

    def run(record, argv, **kwargs):
        calls.append(argv)
        if saved_url in argv:
            raise BrowserServiceError("saved page unavailable", code="cli_command_failed")
        if argv[0] == "eval":
            return json.dumps({"text": "new page", "links": []})
        return ""

    worker._run = run
    worker._page_state = lambda *a, **k: {"url": target_url}
    result = worker._execute_ready(
        key=key, action=action, args={"url": target_url}, persistent=True, timeout_ms=1000
    )
    assert calls[0][0] == "open" and "about:blank" in calls[0]
    assert any(arg.startswith("--profile=") for arg in calls[0])
    assert not any(saved_url in call for call in calls)
    assert sum(call[0] == "goto" and target_url in call for call in calls) == 1
    assert result["session"]["recovered"] is False
    assert json.loads(worker._profile_meta_path(key).read_text())["last_url"] == target_url


def test_failed_restore_reports_new_url_recovery_without_reset(tmp_path: Path) -> None:
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    key = "d" * 64
    saved_url = "https://unreachable.invalid/old"
    worker._read_profile_meta = lambda _: {"last_url": saved_url}
    closed = []
    worker._close_named = lambda record, **kwargs: closed.append(record.key)
    profile = worker.paths.profiles / key / "user-data"
    profile.mkdir(parents=True)
    marker = profile / "login-fixture"
    marker.write_text("preserved")

    def run(record, argv, **kwargs):
        if argv[0] == "goto":
            raise BrowserServiceError("offline", code="cli_command_failed")
        return ""

    worker._run = run
    with pytest.raises(BrowserServiceError) as error:
        worker._execute_ready(key=key, action="read", args={}, persistent=True, timeout_ms=1000)
    assert error.value.code == "page_restore_failed"
    assert "read_browser_page" in str(error.value)
    assert "offline" in str(error.value)
    assert closed == [key]
    assert key not in worker.sessions
    assert marker.read_text() == "preserved"
    # An explicit new URL is usable immediately after this failure.
    worker._run = lambda *a, **k: ""
    worker._page_state = lambda *a, **k: {"url": "https://example.com/new"}
    result = worker._execute_ready(
        key=key, action="navigate", args={"url": "https://example.com/new"},
        persistent=True, timeout_ms=1000,
    )
    assert result["session"]["running"] is True
    assert marker.read_text() == "preserved"


def test_restore_without_new_url_and_existing_session_reuse(tmp_path: Path) -> None:
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    key = "e" * 64
    url = "https://example.com/old"
    worker._read_profile_meta = lambda _: {"last_url": url}
    calls = []
    worker._run = lambda record, argv, **kwargs: calls.append(argv) or ""
    record, recovered = worker._ensure_session(key, persistent=True, timeout_ms=1000)
    assert recovered is True
    assert calls[-1] == _cli_args("goto", url)
    count = len(calls)
    same, recovered = worker._ensure_session(key, persistent=True, timeout_ms=1000)
    assert same is record and recovered is False
    assert len(calls) == count


def test_startup_error_is_not_misreported_as_page_restore_failure(tmp_path: Path) -> None:
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    worker._read_profile_meta = lambda _: {"last_url": "https://example.com/old"}
    worker._close_named = lambda *a, **k: None
    def run(*args, **kwargs):
        raise BrowserServiceError("cannot start browser", code="cli_unavailable")
    worker._run = run
    with pytest.raises(BrowserServiceError) as error:
        worker._ensure_session("f" * 64, persistent=True, timeout_ms=1000)
    assert error.value.code == "cli_unavailable"
    assert not worker.sessions


def test_cache_cleanup_skips_restore_and_preserves_saved_profile(tmp_path: Path) -> None:
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    key = "1" * 64
    meta = worker._profile_meta_path(key)
    meta.parent.mkdir(parents=True)
    saved = '{"last_url":"https://unreachable.invalid/","last_used_at":123}'
    meta.write_text(saved)
    calls = []

    def run(record, argv, **kwargs):
        calls.append(argv)
        if argv[0] == "goto":
            raise AssertionError("cache cleanup must not restore the saved page")
        return json.dumps({"cache_cleared": True, "cache_kind": "http"}) if argv[0] == "run-code" else ""

    worker._run = run
    result = worker._execute_ready(
        key=key, action="clear_cache", args={}, persistent=True, timeout_ms=1000
    )
    assert result["cache_cleared"] is True
    assert meta.read_text() == saved
    assert calls[0][0] == "open" and "about:blank" in calls[0]
    assert calls[1][0] == "run-code"
    worker._run = lambda *a, **k: '{}'
    with pytest.raises(BrowserServiceError, match="did not confirm"):
        worker._execute_ready(key=key, action="clear_cache", args={}, persistent=True, timeout_ms=1000)


def test_click_preserves_cli_tabs_without_selecting_or_extra_query(tmp_path):
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    output = '### Ran Playwright code\nclick\n### Open tabs\n- 0: (current) [Parent](https://example.com)\n- 1: [Popup](https://example.com/popup)\n### Page\nparent\n### Snapshot\nlarge snapshot'
    with patch.object(worker, '_run', return_value=output) as run:
        result = worker._dispatch_action(SimpleNamespace(), action='click', args={'target': 'e1'}, timeout_ms=1000)
    assert 'Popup' in result['open_tabs']
    assert '(current)' in result['open_tabs']
    assert 'Snapshot' not in result['open_tabs']
    assert 'manage_browser_tabs' in result['next_step']
    assert run.call_count == 1
    assert run.call_args.kwargs['raw'] is False


def test_click_without_tab_report_and_failed_click_keep_existing_semantics(tmp_path):
    worker = _PlaywrightCliWorker(runtime_root=tmp_path, max_concurrency=1)
    with patch.object(worker, '_run', return_value='### Page\nparent'):
        assert worker._dispatch_action(SimpleNamespace(), action='click', args={'target': 'e1'}, timeout_ms=1000) == {}
    with patch.object(worker, '_run', side_effect=BrowserServiceError('timeout', code='command_timeout')) as run:
        with pytest.raises(BrowserServiceError) as failure:
            worker._dispatch_action(SimpleNamespace(), action='click', args={'target': 'e1'}, timeout_ms=1000)
    assert failure.value.state_unknown
    assert not failure.value.retryable
    assert run.call_count == 1
