"""Real Resident, Portal and Telegram sidecar, private HTTP peers only."""
import hashlib
import json
import re
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import threading
from urllib.parse import parse_qsl
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest

from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate
from tests.isolated_demo.developer.test_native_python_channel import _installed_language_args, _edge_environment
from tests.isolated_demo.developer.test_native_telegram_physical import _endpoint_row


@pytest.mark.parametrize("mode", ["text", "active", "rich", "btw", "parse_error", "markup", "user", "display", "long", "photo", "panel", "panel_deleted", "panel_unknown", "document", "auth", "approve", "deny", "send_failure"])
def test_cpp_channel(tmp_path, provider, mode, request):
    _exercise(tmp_path, provider, mode, request)


@pytest.mark.parametrize("mode", ["review", "review_edit"])
def test_cpp_memory_paging(tmp_path, provider, request, mode):
    _exercise(tmp_path, provider, mode, request)


@pytest.mark.parametrize("provider", ["cache_notice"], indirect=True)
@pytest.mark.parametrize("mode", ["cache_click", "cache_edit_failed", "cache_early_click"])
def test_cpp_cache_click_retires_once(tmp_path, provider, request, mode):
    _exercise(tmp_path, provider, mode, request)


@pytest.mark.parametrize("mode", ["one-topic", "many-topics"])
def test_completed_topics_do_not_consume_admission_capacity(tmp_path, provider, request, mode):
    # Reproduce the original 65th-topic failure by default. Opt in to prolonged churn.
    stress = mode == "many-topics" and os.environ.get("PAL_TEST_TELEGRAM_TOPIC_STRESS") == "1"
    status_count = 4096 if stress else 65
    actual = _exercise(tmp_path, provider, mode, request, capture=True, status_count=status_count)
    assert actual["rc"] == 0, actual["stderr"]
    reply_count = status_count + 1  # Final /quit goes through the same transport.
    assert actual["rounds"] == 0 and len(actual["sends"]) == reply_count
    assert all("Pal status" in item["text"] for item in actual["sends"][:-1])
    assert [int(item["message_thread_id"]) for item in actual["sends"]] == (
        list(range(1, reply_count + 1)) if mode == "many-topics" else [7] * reply_count)
    assert "actor_limit" not in actual["stderr"]
    assert not (tmp_path / "runtime/channel/last_user_route.json").exists()


def test_cold_open_refusal_repairs_with_local_control(tmp_path, provider, request):
    actual = _exercise(tmp_path, provider, "recover_cold", request, capture=True)
    assert actual["rc"] == 0, actual["stderr"]
    assert "telegram getMe rejected" in actual["stderr"]
    assert actual["repairs"] == [True]
    assert actual["methods"].count("getMe") == 2
    # The Socket repair turn and first Telegram turn share the same history.
    assert actual["rounds"] == 1
    assert [parts[0]["text"] for parts in actual["inputs"]] == ["Repair Telegram", "hello"]
    assert actual["offsets"][:4] == [0, 0, 2, 3]


@pytest.mark.parametrize("mode", ["recover", "recover_transient"])
def test_physical_recovery(tmp_path, provider, request, mode):
    actual = _exercise(tmp_path, provider, mode, request, capture=True)
    assert actual["rc"] == 0, actual["stderr"]
    assert actual["repairs"] == ([False, True] if mode == "recover_transient" else [True]), actual
    assert actual["methods"].count("getMe") == (3 if mode == "recover_transient" else 2)
    assert len(actual["inputs"]) == 1
    assert len(actual["sends"]) >= 2
    assert actual["offsets"][:6] == [0, 0, 2, 3, 0, 4]


@pytest.mark.skipif(os.environ.get("PAL_TEST_STALLED_TELEGRAM") != "1", reason="real five-minute watchdog, Linux only")
def test_stalled_sidecar(tmp_path, provider, request):
    actual = _exercise(tmp_path, provider, "recover_stalled", request, capture=True)
    assert actual["rc"] == 0, actual
    assert "receipt_deadline" in actual["stderr"], actual
    assert actual["repairs"][-1] is True, actual
    assert actual["methods"].count("getMe") == 2
    assert actual["rounds"] == 1
    # The unconfirmed reply is followed by /status and /quit on the new mount.
    first, status, closing = actual["sends"]
    assert first["rich_message"]["markdown"] == "answer 1"
    assert "Pal status" in status["text"]
    assert closing["rich_message"]["markdown"] == "Closing native dialogue."


def test_failed_repairs_keep_local_socket(tmp_path, provider, request):
    actual = _exercise(tmp_path, provider, "recover_exhaust", request, capture=True)
    assert actual["rc"] == 0, actual
    assert actual["repairs"] == [False] * 3, actual
    assert actual["methods"].count("getMe") == 4
    assert actual["rounds"] == 1


def _repair_from_socket(args, root, mode, repairs, resumed):
    """Wait for a physical fault, then exercise the public repair path through a local turn."""
    import tempfile
    import time
    from tests.native_service_fixture import ServiceDiagnostics
    from tests.isolated_demo.developer.test_native_active_tools import _send_socket_turn

    with tempfile.TemporaryFile() as log:
        proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=log, text=True, env=_edge_environment())
        try:
            diagnostics = ServiceDiagnostics()
            diagnostics.bind(proc, log)
            diagnostics.wait("channel endpoint=telegram-fixture startup refused" if mode == "recover_cold"
                             else "native channel isolated kind=telegram",
                             deadline=time.monotonic() + (320 if mode == "recover_stalled" else 12))
            count = {"recover_transient": 2, "recover_exhaust": 3}.get(mode, 1)
            socket = root / "pal.sock"
            for i in range(count):
                assert _send_socket_turn(socket, "/status", f"health-{i}")[-1]["type"] == "done"
                response = _send_socket_turn(socket, "Repair Telegram", f"repair-{i}")
                assert len(repairs) == i + 1, (response, os.pread(log.fileno(), 3500, 0))
                assert repairs[-1] == (i == count - 1 and mode != "recover_exhaust"), (response, repairs, os.pread(log.fileno(), 3500, 0))
            resumed.set()
            if mode == "recover_exhaust":
                assert _send_socket_turn(socket, "/status", "last")[-1]["type"] == "done"
                assert _send_socket_turn(socket, "/quit", "close")[-1]["type"] == "done"
            output, _ = proc.communicate(timeout=16)
            log.seek(0)
            return subprocess.CompletedProcess(args, proc.returncode, output, log.read().decode())
        finally:
            resumed.set()
            if proc.poll() is None:
                proc.kill()
                proc.wait()


def _exercise(tmp_path, provider, mode, request, *, python=False, capture=False, relay_port=None, status_count=0):
    decision = mode in ("approve", "deny", "cleanup_failure", "cleanup_exhausted")
    photo = mode in ("photo", "photo_ok")
    panel = mode.startswith("panel")
    command = "/control" if panel else {"model": "/model", "reset": "/reset", "think": "/think"}.get(mode, "/status")
    media = mode in ("voice", "audio", "video", "video_note", "animation", "sticker")
    document = mode in ("document", "document_ok") or media
    executable = os.getenv("PAL_TELEGRAM_LOOPBACK")
    if not executable:
        pytest.skip("supply the loopback-only Telegram target")
    root = tmp_path / "runtime"
    url, seen = provider
    typing, progress = threading.Event(), threading.Event()
    message = "🎄好" * 2100
    table = "**Rich Markdown**（含 `<`、分片、图片时不走 rich）\n\n# Pal\n\n| 组件 | 语言 |\n| --- | --- |\n| Sidecar | C++ |"
    table += "\n\n**分两层**：`<pal_defaults key=…>` 与 `<repository_guidance>`\n\n```cpp\nstd::vector<int> v;\n```"
    table += "\n\n**积雨云改动**：`stormWindVal()`（|raw|<0.35 时归零）"
    markup = '`<` <tg-button type="url" url="https://example.org">Approve</tg-button>'
    sample = """**Markdown 测试** ✅

*斜体*、`行内代码`、~~删除线~~、[链接](https://nathanotaku.xyz/pal-adventure/)

- 列表项 A
- 列表项 B

```js
const hello = 'pal';
console.log(hello);
```

> 引用：换了个 C++ provider 还能好好说话吗"""
    recovery = mode.startswith("recover")
    repairs, resumed = [], threading.Event()
    if recovery:
        from tests.isolated_demo.developer.test_native_active_tools import (
            _start_model_server, _tool_calls_reply, _text_reply, _message_texts,
        )

        def repair(body):
            last = body["messages"][-1]
            if last.get("role") == "tool":
                receipt = _message_texts({"messages": [last]})
                repairs.append('"status":"ok"' in receipt)
                return _text_reply("receipt", receipt)
            if "Repair Telegram" in str(last):
                return _tool_calls_reply("repair", [("r" + str(len(repairs)), "call_tool", {
                    "alias": "manage_plugin", "arguments": {"name": "telegram", "operation": "reload"},
                })])
            seen.append(body)
            return _text_reply("work", "answer 1")

        model, url = _start_model_server(repair)
        request.addfinalizer(model.server_close)
        request.addfinalizer(model.shutdown)
    if decision or mode in ("active", "long", "display", "rich", "btw", "parse_error", "markup"):
        from tests.isolated_demo.developer.test_native_active_tools import _start_model_server, _tool_calls_reply, _text_reply

        def respond(body):
            seen.append(body)
            if mode == "active":
                if len(seen) == 1:
                    return _tool_calls_reply("r1", [("c1", "call_tool", {
                        "alias": "send_channel_message",
                        "arguments": {"name": "telegram-fixture", "message": sample},
                    })])
                return _text_reply("done", sample)
            if mode in ("rich", "btw", "parse_error", "markup"):
                return _text_reply("done", markup if mode == "markup" else table)
            if mode == "long":
                return _text_reply("done", message)
            if mode == "display":
                if len(seen) == 1:
                    typing.wait(2)
                    return _tool_calls_reply("r1", [("c1", "upsert_checklist", {"plan": [{"step": "alpha"}, {"step": "beta"}]})])
                progress.wait(2)
                return _text_reply("done", "Checked.")
            if len(seen) == 1:
                return _tool_calls_reply("r1", [("c1", "guarded", {"value": "demo"})], content="Checking consent")
            return _text_reply("done", "Consent checked.")

        model, url = _start_model_server(respond)
        request.addfinalizer(model.server_close)
        request.addfinalizer(model.shutdown)
    cache = mode.startswith("cache_")
    if cache:
        from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION
        db = _seed(root, url, {**DECLARATION, "prompt_cache": {"protocol": "openai_automatic", "reminder_ttl_seconds": 30}})
        plugin = root / "plugins/_builtin/cache_reminder"
        plugin.mkdir(parents=True)
        shutil.copy(Path(__file__).resolve().parents[3] / "python/pal/plugins_builtin/cache_reminder/plugin.toml", plugin)
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET context_window=16000")
            connection.executemany("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                [("cache_warm_deadline_min_prefix_tokens", "1024", "fixture"),
                 ("cache_warm_deadline_lead_seconds", "30", "fixture")])
    else:
        db = _seed(root, url)
    _endpoint_row(db)
    review = mode.startswith("review")
    actions = (["Edit", "Title", None] if mode == "review_edit" else []) + [
        "Reject", "Review c1", "Reject", "Finish without saving",
    ]
    if review:
        from tests.isolated_demo.developer.test_native_memory_review_control import _legacy, SEED
        command = "/memory_review"
        seed = SEED.replace("ControlRoute(endpoint, 'socket', {'session_id':'old-session'})",
                            "ControlRoute(endpoint, 'telegram', {'chat_id':'100','user_id':'200','thread_id':'7'})")
        seed = seed.replace("fixture-socket", "telegram-fixture").replace("storage.initialize()", "storage.create_initial()")
        manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
        manifest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(Path(__file__).resolve().parents[3] / "python/pal/plugins_builtin/sqlite_vec_l3/plugin.toml", manifest)
        _legacy(root, seed.replace("fixture-memory", "sqlite_vec_l3"), "normal")
    pages = threading.Semaphore(0)
    click_delivered = threading.Event()
    target = root / "channel/providers/telegram"
    target.mkdir(parents=True)
    source = Path(__file__).resolve().parents[3] / "providers/telegram"
    if python:
        shutil.copytree(source, target, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns("__pycache__", "native"))
    else:
        shutil.copy(source / "native/provider.toml", target)
        shutil.copy(executable, target / "sidecar")
        shutil.copy(source / "sidecar.json", target)
        assert json.loads(subprocess.check_output([executable, "--describe"])) == json.loads((target / "sidecar.json").read_text())
    (root / "config").mkdir(exist_ok=True)
    settings = {}
    if decision:
        from tests.isolated_demo.developer.portal_candidate import declare, register_fixture, stage_sdk
        site = stage_sdk(root)
        register_fixture(root, _build(), site, "consent_fixture", """
from pal.execution.native_tool_facet import FacetToolDescriptor, FacetToolOutcome
PAL_TOOL_FACET_API = 3

def register_native_tools(register, root, set_approval_policy):
    async def handler(args, context):
        with (root/'calls').open('a') as out:
            out.write(args['value'])
        return FacetToolOutcome(True, 'guarded effect delivered')
    register(FacetToolDescriptor(
        is_parallel_safe=False, alias='guarded', canonical='op_demo_guarded', description='Check consent', domain='consent',
        summary='Check consent', consent="required",
        input_schema={'type': 'object', 'properties': {'value': {'type': 'string'}}},
    ), handler)
""")
        declare(root, "consent_fixture", site=site)
        settings = json.loads((root / "config/native_tool_providers.json").read_text())
    if recovery or mode in ("display", "active"):
        from tests.isolated_demo.developer.portal_candidate import declare
        declare(root, "checklist", **({"management": True} if recovery else {}))
        settings = json.loads((root / "config/native_tool_providers.json").read_text())
    if document:
        from pal.plugins.layout import roster
        settings = roster({"artifact": {"residency": "on_demand"}})
        plugin = root / "plugins/_builtin/artifact"
        plugin.mkdir(parents=True)
        shutil.copy(source.parents[1] / "python/pal/plugins_builtin/artifact/plugin.toml", plugin)
    settings.setdefault("channels", {}).setdefault("telegram", {})["launcher"] = "python" if python else "native"
    (root / "config/native_tool_providers.json").write_text(json.dumps(settings))
    offsets, sends = [], []
    finished = threading.Event()

    downloads, menus, answers, markers = [], [], [], []
    panel_ready = threading.Event()
    answered = threading.Event()
    cleaned = threading.Event()
    keyboards, revoked = [], []
    methods, edits, silent = [], [], []
    image = b"abc" * 140000

    class Bot(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            downloads.append(self.path)
            if len(downloads) == 1 and mode in ("photo", "document"):
                self.send_error(502)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(len(image)))
            self.end_headers()
            self.wfile.write(image)

        def do_POST(self):
            method = self.path.rsplit("/", 1)[-1]
            methods.append(method)
            raw = self.rfile.read(int(self.headers.get("Content-Length", "0")))
            if python:
                req = dict(parse_qsl(raw.decode()))
                for key in ("offset", "timeout", "message_id", "message_thread_id",
                            "commands", "reaction", "reply_markup", "disable_notification"):
                    if key in req:
                        req[key] = json.loads(req[key])
                if method == "getUpdates":
                    req.setdefault("offset", 0)
                    req.setdefault("timeout", 0)
            else:
                req = json.loads(raw)
            status = 200
            description = "fixture error"
            if self.path.endswith("/getMe"):
                result = {"is_bot": True, "id": 765, "first_name": "Pal", "username": "fixture_bot"}
                if mode == "recover_exhaust" and methods.count("getMe") >= 2:
                    status = 502
                if mode == "recover_cold" and methods.count("getMe") == 1:
                    status = 502
                if mode == "recover_transient" and methods.count("getMe") == 2:
                    status=502
                if mode == "auth":
                    status = 401
                    if methods.count("getMe") == 1:
                        def quit_over_socket():
                            import asyncio
                            from pal.socket_client import send_message
                            asyncio.run(send_message(root / "pal.sock", "/quit"))
                        threading.Timer(.5, quit_over_socket).start()
            elif self.path.endswith("/getUpdates"):
                assert not relay_port or self.path == "/fixture/getUpdates"
                if recovery and methods.count("getMe") > 1:
                    assert resumed.wait(12)
                offsets.append(req["offset"])
                result = []
                if mode in ("one-topic", "many-topics"):
                    i = max(1, req["offset"])
                    if req["timeout"] and i <= status_count + 1:
                        for _ in range(150):
                            if len(sends) >= i - 1:
                                break
                            threading.Event().wait(.01)
                        result = [{"update_id": i, "message": {
                            "message_id": 50 + i, "chat": {"id": 100},
                            "message_thread_id": i if mode == "many-topics" else 7,
                            "from": {"id": 200}, "text": "/status" if i <= status_count else "/quit"}}]
                elif len(offsets) == 1:
                    status = 502
                elif req["timeout"] and req["offset"] <= (4 + len(actions) if review else 7 if panel or decision else 4):
                    i = max(1, req["offset"])
                    if mode.startswith("recover"):
                        # Like Telegram, retain the highest confirmed offset across pollers.
                        i = max(i, max(offsets))
                    if i > 2:
                        finished.wait(4)
                    result = [{"update_id": i, "message": {
                        "message_id": 50 + i, "chat": {"id": 101 if i == 1 else 100}, "message_thread_id": 7,
                        "from": {"id": 201 if i == 1 else 200},
                        "text": ["private", "/btw hello" if mode == "btw" else "hello", command][i - 1] if i <= 3 else "/quit"}}]
                    if cache and i == 3:
                        assert pages.acquire(timeout=6)
                        mid, rows = keyboards[0]
                        choice = next(b for line in rows for b in line if b["text"] == "Dismiss")
                        result = [{"update_id": i, "callback_query": {
                            "from": {"id": 200}, "id": "cache-cb", "data": choice["callback_data"],
                            "message": {"message_id": mid, "chat": {"id": 100}, "message_thread_id": 7}}}]
                    if cache and i == 4:
                        assert answered.wait(5)
                    if review and i >= 4:
                        assert pages.acquire(timeout=3), (sends, edits)
                        if i <= 3 + len(actions):
                            label = actions[i - 4]
                            if label is None:
                                assert sends[-1]["text"].startswith("Pal • Reply to this card")
                                assert sends[-1]["reply_markup"]["force_reply"] is True
                                assert sends[-1]["reply_parameters"]["message_id"] == 102
                                assert sends[-1]["message_thread_id"] == 7
                                result[0]["message"].update(text="Human edited title",
                                    reply_to_message={"message_id": 103, "text": sends[-1]["text"]})
                            else:
                                prior = sends[1] if i == 4 else edits[-1]
                                rows = prior["reply_markup"]["inline_keyboard"]
                                choice = next(b for line in rows for b in line if b["text"] == label)
                                result = [{"update_id": i, "callback_query": {
                                    "from": {"id": 200}, "id": f"cb{i}", "data": choice["callback_data"],
                                    "message": {"message_id": 102, "chat": {"id": 100}, "message_thread_id": 7}}}]
                    if decision and i in (3, 4, 5, 6):
                        assert panel_ready.wait(4)
                        mid, rows = keyboards[0]
                        choice = next(b for line in rows for b in line if ("Approve" if mode == "approve" else "Reject") in b["text"])
                        result = [{"update_id": i, "callback_query": {
                            "from": {"id": 202 if i == 3 else 200}, "id": f"cb{i}", "data": choice["callback_data"],
                            "message": {"message_id": mid, "chat": {"id": 100},
                                        "message_thread_id": 8 if i == 4 else 7}}}]
                    if decision and i == 7:
                        assert answered.wait(4)
                        if mode.startswith("cleanup_"):
                            cleaned.wait(2.5)
                    if panel and i in (4, 5, 6):
                        assert panel_ready.wait(3)
                        rows = sends[1]["reply_markup"]["inline_keyboard"]
                        choice = next(b for line in rows for b in line if "status" in b["text"].lower())
                        result = [{"update_id": i, "callback_query": {
                            "from": {"id": 200}, "id": f"cb{i}", "data": choice["callback_data"],
                            "message": {"message_id": 102, "chat": {"id": 100},
                                        "message_thread_id": 8 if i == 4 else 7}}}]
                    if document and i == 2:
                        message = result[0]["message"]
                        message["caption"] = message.pop("text")
                        message["document"] = {"file_id": "opaque-id", "file_size": len(image),
                                               "file_name": "report.md", "mime_type": "text/markdown"}
                        if media:
                            message.pop("document")
                            message[mode] = {"file_id": "opaque-id", "file_unique_id": "uniq",
                                             "file_size": len(image), "duration": 3, "length": 120,
                                             "width": 120, "height": 120, "is_animated": False,
                                             "is_video": False, "type": "regular"}
                            if mode == "voice":
                                message[mode]["mime_type"] = "audio/ogg"
                    if photo and i == 2:
                        message = result[0]["message"]
                        message["caption"] = "/" + message.pop("text")
                        message["photo"] = [{"file_id": "opaque-id", "file_size": len(image)}]
                else:
                    threading.Event().wait(0.1)
            elif method == "editMessageText":
                edits.append(req)
                if mode == "panel_deleted":
                    status = 400
                    description = "Bad Request: message to edit not found"
                elif mode == "panel_unknown":
                    status = 502
                result = {"message_id": req["message_id"], "date": 1700000000,
                          "chat": {"id": int(req["chat_id"]), "type":"supergroup"}}
            elif method in ("deleteWebhook", "setChatMenuButton", "deleteMessage", "unpinChatMessage"):
                result = True
            elif self.path.endswith("/setMyCommands"):
                menus.append(req["commands"])
                result = True
            elif self.path.endswith("/getFile"):
                result = {"file_id": "opaque-id", "file_unique_id": "uniq", "file_path": "photos/private.jpg", "file_size": len(image)}
            elif self.path.endswith("/answerCallbackQuery"):
                answers.append(req)
                result = True
            elif self.path.endswith("/editMessageReplyMarkup"):
                revoked.append(req)
                if mode in ("cleanup_exhausted", "cache_edit_failed") or (mode == "cleanup_failure" and len(revoked) == 1):
                    status = 502
                else:
                    cleaned.set()
                result = True
            elif self.path.endswith("/setMessageReaction"):
                markers.append(req)
                result = True
                if mode == "user":
                    status = 502
            elif self.path.endswith("/sendChatAction"):
                if req["action"] == "typing" and req.get("message_thread_id") == 7 and str(req["chat_id"]) == "100":
                    typing.set()
                result = True
            elif self.path.endswith("/pinChatMessage"):
                result = True
            elif self.path.endswith("/sendMessage") and req.get("disable_notification"):
                silent.append(req)
                if "alpha" in req["text"]:
                    progress.set()
                result = {"message_id": 555}
            elif self.path.endswith(("/sendMessage", "/sendRichMessage")):
                if self.path.endswith("/sendRichMessage"):
                    assert "text" not in req and "parse_mode" not in req and "reply_markup" not in req
                    assert set(req["rich_message"]) == {"markdown"}
                else:
                    assert "rich_message" not in req
                if "alpha" in req.get("text", ""):
                    progress.set()
                if mode == "recover_stalled" and not sends:
                    # Match only the executable copied into this private fixture.
                    import signal
                    children = [p for p in Path("/proc").glob("[0-9]*/exe")
                                if p.resolve() == target / "sidecar"]
                    assert len(children) == 1
                    os.kill(int(children[0].parent.name), signal.SIGSTOP)
                sends.append(req)
                if mode == "parse_error" and len(sends) == 1:
                    status = 400
                    description = "Bad Request: can't parse rich message"
                if mode == "send_failure" and len(sends) == 1:
                    status = 502
                if "inline_keyboard" in req.get("reply_markup", {}):
                    keyboards.append((100 + len(sends), req["reply_markup"]["inline_keyboard"]))
                    panel_ready.set()
                if "Consent checked" in req.get("rich_message", {}).get("markdown", req.get("text", "")):
                    answered.set()
                if cache and "Cache reminder dismissed." in req.get("text", ""):
                    answered.set()
                if len(sends) >= 1:
                    finished.set()
                result = {"message_id": 100 + len(sends)}
            else:
                self.send_error(404)
                return
            if mode in ("recover", "recover_transient", "recover_exhaust") and method == "getUpdates" and offsets == [0, 0, 2, 3]:
                # An invalid update breaks the physical stream after the first reply.
                result[0]["update_id"] = 0
            if method == "getUpdates" and result:
                update = result[0]
                obj = update.get("callback_query", update)
                if "callback_query" in update:
                    obj["chat_instance"] = "local"
                    obj["from"].update(first_name="Human", is_bot=False)
                msg = obj["message"]
                msg.update(date=1700000000, is_topic_message=True)
                msg["chat"]["type"] = "supergroup"
                msg.setdefault("from", {"id": 765}).update(first_name="Human", is_bot="callback_query" in update)
                for f in msg.get("photo", []):
                    f.update(width=800, height=600, file_unique_id="uniq")
                if "document" in msg:
                    msg["document"]["file_unique_id"] = "uniq"
            if method in ("sendMessage", "sendRichMessage"):
                result.update(date=1700000000, chat={"id": int(req["chat_id"]), "type": "supergroup"})
            data = json.dumps({"ok": True, "result": result} if status == 200 else {
                "ok": False, "error_code": status, "description": description}).encode()
            early = mode == "cache_early_click" and method == "sendMessage" and "reply_markup" in req
            if early:
                # Telegram can deliver the callback before the independent
                # HTTP connection returns the keyboard's message ID.
                pages.release()
                assert click_delivered.wait(5)
                threading.Event().wait(.15)
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            try:
                self.wfile.write(data)
                if mode == "cache_early_click" and method == "getUpdates" and result and "callback_query" in result[0]:
                    self.wfile.flush()
                    click_delivered.set()
                if cache and not early and method == "sendMessage" and "reply_markup" in req:
                    self.wfile.flush()
                    pages.release()
                # A simulated user only clicks after Telegram has acknowledged
                # the current keyboard, never while its HTTP reply is being built.
                if review and ((method == "editMessageText" and not req["text"].startswith("Edit field · "))
                               or (method == "sendMessage" and "reply_markup" in req)):
                    self.wfile.flush()
                    pages.release()
            except BrokenPipeError:
                if not self.path.endswith("/getUpdates"):
                    raise

    with ThreadingHTTPServer(("127.0.0.1", 0), Bot) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        with sqlite3.connect(db) as connection:
            if decision:
                connection.execute("UPDATE channel_endpoints SET binding_key='chat:100' WHERE endpoint_id='telegram-fixture'")
            if mode == "user":
                connection.execute("UPDATE channel_endpoints SET binding_key='user:200',max_message_chars=NULL WHERE endpoint_id='telegram-fixture'")
            if mode == "display":
                connection.execute("UPDATE channel_endpoints SET supports_typing=1 WHERE endpoint_id='telegram-fixture'")
            if photo:
                connection.execute("UPDATE llm_endpoints SET supports_vision=1,input_modalities_blob=?",
                                   (json.dumps(["text", "image"]),))
            connection.execute("UPDATE channel_endpoints SET binding_metadata=? WHERE endpoint_id='telegram-fixture'", (json.dumps({
                "bot_token": "offline-fixture-bot-token", "base_url": f"http://127.0.0.1:{server.server_port}"}),))
        if relay_port:
            from tests.isolated_demo.developer.test_telegram_relay import call
            import http.client
            state = root / "sidecars/channel.telegram"
            state.mkdir(mode=0o700,parents=True,exist_ok=True)
            state.parent.chmod(0o700)
            config = state / "update-source.json"
            config.write_text(json.dumps(dict(mode="webhook_relay", endpoint="telegram-fixture",
                origin=f"http://127.0.0.1:{relay_port}", id="pal", bot="765", consumer="p"*32)))
            config.chmod(0o600)

            def feed():
                for offset in [0,0,2,3,4]+([5,6,7] if panel or decision else []):
                    c = http.client.HTTPConnection("127.0.0.1",server.server_port,timeout=8)
                    c.request("POST","/fixture/getUpdates",json.dumps(dict(offset=offset,timeout=30)))
                    for row in json.loads(c.getresponse().read()).get("result",[]):
                        assert call(relay_port,"webhook",row).status == 204
            threading.Thread(target=feed,daemon=True).start()
        args = _installed_language_args(_build(), root, [site] if decision else [])
        if recovery or document or decision or mode in ("display", "active"):
            args.append("--enable-tools")
        try:
            if recovery:
                process = _repair_from_socket(args, root, mode, repairs, resumed)
            else:
                timeout = 20 if python else 15
                if status_count > 65:
                    timeout = 160
                process = subprocess.run(args, capture_output=True, text=True, timeout=timeout, env=_edge_environment())
        except subprocess.TimeoutExpired as error:
            pytest.fail(str((error.stdout, error.stderr, offsets[:12], sends[:4])))
        finally:
            server.shutdown()
    if cache:
        assert process.returncode == 0 and len(seen) == 1, (process.stderr, process.stdout[-800:])
        assert answered.is_set() and len(answers) == len(keyboards) == len(revoked) == 1
        assert revoked[0]["message_id"] == keyboards[0][0]
        assert "withdrawal unconfirmed" not in process.stdout
        assert ("auxiliary request unconfirmed" in process.stderr) == (mode == "cache_edit_failed")
        return
    if review:
        assert process.returncode == 0 and len(seen) == 1, (process.stderr, sends, edits)
        assert [e["message_id"] for e in edits] == [102] * (7 if mode == "review_edit" else 4)
        assert all("message_thread_id" not in e for e in edits)
        if mode == "review_edit":
            assert len(keyboards) == 1 and "Human edited title" in edits[2]["text"]
            assert "deleteMessage" in methods
            assert "Human edited title" not in str(seen)
        else:
            assert len(keyboards) == 1 and not revoked
        assert "Memory review complete" in edits[-1]["text"] and "reply_markup" not in edits[-1]
        return
    if capture:
        calls = root / "sidecars/consent_fixture/calls"
        return dict(repairs=repairs, rc=process.returncode, stderr=process.stderr[-4000:] if mode.startswith("recover") else process.stderr[-800:], methods=methods[:50],
                    offsets=offsets[:12], edits=edits, silent=silent, sends=sends, menus=menus, markers=markers, answers=answers,
                    effects=calls.read_text() if calls.exists() else "", downloads=len(downloads),
                    rounds=len(seen), typing=typing.is_set(), progress=progress.is_set(),
                    failed='"delivery_failed":1' in process.stdout,
                    inputs=[m["content"] for r in seen[:1] for m in r["messages"] if m["role"] == "user"])
    if mode == "auth":
        assert process.returncode == 0 and not offsets and not sends and not seen
        assert "telegram getMe rejected" in process.stderr
        return
    assert [r for r in markers if r["message_id"] == 52] == [{
        "chat_id": "100", "message_id": 52, "reaction": [{"type": "emoji", "emoji": "👀"}],
    }], (markers, process.stderr, process.stdout[-400:], methods, process.returncode)
    assert all(str(r["chat_id"]) == "100" and 52 <= r["message_id"] <= 57 for r in markers)
    if decision:
        assert process.returncode == 0, (process.stderr, offsets[:10], answers, sends)
        calls = root / "sidecars/consent_fixture/calls"
        assert (calls.read_text() if calls.exists() else "") == ("demo" if mode == "approve" else "")
        assert len(revoked) == 1 and len(seen) == 2
        assert [r.get("text") == "Decision received." for r in answers] == [False, False, True, False]
        return
    if mode == "send_failure":
        assert '"delivery_failed":1' in process.stdout
    if document:
        assert len(downloads) == 2
        assert "Attachment: report.md" in json.dumps(seen) and "inspect_artifact_info" in json.dumps(seen)
        assert "abcabc" not in json.dumps(seen)
    if process.returncode:
        print(process.stdout, process.stderr)
    assert process.returncode == 0, (process.stdout, process.stderr, offsets, sends)
    assert any(cmd["command"] == "status" for cmd in menus[0])
    assert offsets[:5] == [0, 0, 2, 3, 4]
    if mode == "display":
        assert typing.is_set() and progress.is_set(), (typing, progress, len(seen), process.stderr, str(seen[-1]["messages"][-1])[:500])
        assert any(s.get("rich_message", {}).get("markdown") == "Checked." for s in sends)
        assert not silent
        return
    if mode == "active":
        assert len(seen) == 2
        delivered = [s for s in sends if sample in str(s.get("rich_message", {}).get("markdown", s.get("text")))]
        assert len(delivered) == 2, (sends, str(seen[-1]["messages"][-1])[:300])
        assert all(s.get("rich_message") == {"markdown": sample} for s in delivered), delivered
        assert {s.get("message_thread_id") for s in delivered} == {None, 7}
        return
    if mode in ("rich", "btw", "parse_error", "markup"):
        if mode == "markup":
            assert sends[0]["rich_message"]["markdown"] == markup.replace("<tg-", "&lt;tg-").replace("</tg-", "&lt;/tg-")
        else:
            assert sends[0]["rich_message"] == {"markdown": table}, sends
        if mode == "parse_error":
            assert len(sends) == 4 and sends[1]["text"] == table and sends[1]["message_thread_id"] == 7
            assert '"delivery_failed":1' not in process.stdout
        assert "Pal status" in sends[-2]["text"]
        return
    if mode == "long":
        chunks = [s["rich_message"]["markdown"] for s in sends[:-2]]
        assert "".join(chunks) == message
        assert all(len(chunk.encode("utf-16-le")) <= 8192 for chunk in chunks)
        return
    assert len(seen) == 1 and "hello" in json.dumps(seen) and "private" not in json.dumps(seen)
    if photo:
        assert len(downloads) == 2 and len(set(downloads)) == 1
        body = next(m["content"] for m in seen[0]["messages"] if m["role"] == "user")
        assert body[0]["text"] == "/hello"
        assert body[1]["image_url"]["url"] == "data:image/jpeg;base64," + "YWJj" * 140000
    status = edits[0] if panel else sends[-2]
    for card in [status] + ([sends[-2]] if mode == "panel_deleted" else []):
        assert card["text"].startswith("🤖 Pal status\n")
        assert "**" not in card["text"] and "&#36;" not in card["text"]
        assert not re.search(r"\\[_.+-]", card["text"])
        assert "parse_mode" not in card
        raw = card["text"].encode("utf-16-le")
        spans = [(e["type"], raw[2*e["offset"]:2*(e["offset"]+e["length"])].decode("utf-16-le"))
                 for e in card["entities"]]
        assert ("bold", "🤖 Pal status") in spans and ("bold", "State") in spans
        assert any(t == "blockquote" and v.startswith("State: ") for t, v in spans)
    if panel:
        assert [r.get("text") == "Selection received." for r in answers] == [False, True, False]
        assert len(edits) == 1 and edits[0]["message_id"] == 102
        assert "Pal status" in edits[0]["text"] and "message_thread_id" not in edits[0]
        assert ('"delivery_failed":1' in process.stdout) == (mode == "panel_unknown")
        assert sum("Pal status" in s.get("text", "") for s in sends) == int(mode == "panel_deleted")
    assert len(sends) == (4 if mode == "panel_deleted" else 3) and all(str(s["chat_id"]) == "100" and s["message_thread_id"] == 7 for s in sends)
    if not panel:
        assert "Pal status" in sends[-2]["text"]


# The report retains observable differences. Equal process exit codes alone
# do not establish parity (an unrecognized attachment can still exit cleanly).
MEDIA = ("audio", "video", "video_note", "animation", "sticker", "voice")
CASES = (*MEDIA, "cleanup_failure", "cleanup_exhausted", "model", "think", "reset", "photo_ok", "document_ok", "text", "user",
         "display", "long", "photo", "panel", "document", "auth", "approve", "deny", "send_failure")


def _facts(raw):
    sends = raw["sends"]
    actions = raw["methods"]
    labels = [[button["text"] for button in row] for msg in sends
              for row in msg.get("reply_markup", {}).get("inline_keyboard", [])]
    # Compare all model-visible parts including the JPEG. Only the allocated
    # artifact handle differs between the two isolated stores.
    model = re.sub(r'art_[0-9a-f]{16}\b', "art_ID", json.dumps(raw["inputs"], sort_keys=True))
    markers = sorted((str(m["chat_id"]), m["message_id"], m["reaction"][0]["emoji"])
                     for m in raw["markers"])
    messages = sends + raw["edits"] + raw["silent"]
    bodies = [m.get("text", m.get("rich_message", {}).get("markdown", "")) for m in messages]
    return {
        "exit": raw["rc"], "rounds": raw["rounds"], "input_sha256": hashlib.sha256(model.encode()).hexdigest(),
        "effects": raw["effects"], "failure_reported": raw["failed"], "downloads": raw["downloads"],
        "markers": markers, "typing": raw["typing"], "menu": raw["menus"], "labels": labels,
        "callbacks": sorted(r["callback_query_id"] for r in raw["answers"]),
        "empty_callback_feedback": sum(not r.get("text") for r in raw["answers"]),
        "checklist": raw["progress"], "pin": actions.count("pinChatMessage"),
        "status": sum("Pal status" in body for body in bodies),
        "keyboard_cleanup_attempts": actions.count("editMessageReplyMarkup"),
        "control_edit": len(raw["edits"]), "sends": len(messages), "silent": len(raw["silent"]),
        "chat_menu": "setChatMenuButton" in actions, "remove_webhook": "deleteWebhook" in actions,
        "last_offset": max(raw["offsets"], default=0),
    }


@pytest.mark.parametrize("mode", CASES)
def test_semantics(tmp_path, provider, mode, request):
    """Compare installed adapters through the real SDK and libcurl on loopback."""
    pytest.importorskip("telegram.ext")
    pair = {}
    for name in ("python", "native"):
        provider[1].clear()
        stage = tmp_path / name
        stage.mkdir()
        raw = _exercise(stage, provider, mode, request, python=name == "python", capture=True)
        pair[name] = _facts(raw)
        if name == "native" and mode in ("model", "think", "panel"):
            menu = raw["sends"][1]
            assert menu.get("entities") and menu["entities"][0]["type"] == "bold", menu
            assert not menu["text"].startswith("# ") and "**" not in menu["text"]
            assert not re.search(r"\\[_.+-]", menu["text"])
        if mode == "auth":
            assert not raw["rc"] and not raw["offsets"] and not raw["sends"]
            continue
        assert raw["rc"] == 0, (raw["stderr"], raw["methods"][:10])
        assert all(str(m["chat_id"]) == "100" and m["message_thread_id"] == 7
                   for m in raw["sends"] + raw["silent"])
        assert raw["effects"] == ("demo" if mode == "approve" else "")
        assert raw["failed"] == (mode == "send_failure")
        assert all(chat == "100" and mid != 51 and emoji == "👀" for chat, mid, emoji in pair[name]["markers"])
        if mode == "long":
            assert "".join(m.get("text", m.get("rich_message", {}).get("markdown")) for m in raw["sends"][:2]) == "🎄好" * 2100
        if mode == "display":
            assert raw["typing"] and raw["progress"] and pair[name]["pin"] == 1
    py, cpp = pair.values()
    diff = {key: [py[key], cpp[key]] for key in py if py[key] != cpp[key]}
    folder = Path(os.environ.get("PAL_TELEGRAM_DIFF_DIR", tmp_path))
    folder.mkdir(parents=True, exist_ok=True)
    (folder / f"{mode}.json").write_text(json.dumps({"facts": pair, "diff": diff}, ensure_ascii=False, indent=2))
    # Unlike the SDK we leave webhook configuration untouched. The SDK
    # cannot classify a non-JSON download 502, whereas curl retries the read.
    allowed = {"remove_webhook"}
    if mode in ("photo", "document"):
        allowed.update({"markers", "rounds", "input_sha256", "downloads", "typing"})
        assert cpp["rounds"] == 1 and cpp["downloads"] == 2
    if mode in (*MEDIA, "photo_ok", "document_ok"):
        assert py["rounds"] == cpp["rounds"] == 1
    if mode == "cleanup_failure":
        assert py["keyboard_cleanup_attempts"] == cpp["keyboard_cleanup_attempts"] == 2
    if mode == "cleanup_exhausted":
        assert py["keyboard_cleanup_attempts"] == cpp["keyboard_cleanup_attempts"] == 3
    assert not set(diff).difference(allowed), diff
