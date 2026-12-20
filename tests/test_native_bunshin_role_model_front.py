"""The local HTTP entry a role's model traffic goes through, and the resident using it."""
from __future__ import annotations

import asyncio
import http.client
import json
from pathlib import Path
import shutil
import socket
import sqlite3
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any, cast

import pytest

from pal.bunshin.native_role import NativeRoleCommand, NativeRoleProcess, role_command, role_events
from pal.bunshin.role_model_front import ModelFront, Upstream, model_admission, upstream_for
from pal.bunshin.role_root import issue_role_model
from pal.bunshin.sandbox import NativeRoleSandbox, _bind_installed_language, _python_dependency_paths, _python_sandbox
from pal.foundation import PalV2Database
from pal.foundation.bwrap_permissions import append_bind_path
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
from tests.isolated_demo.developer.test_native_active_tools import _text_reply, _tool_calls_reply
from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION, _build
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment
from tests.test_native_bunshin_native_role import IDENTITY, _language_paths, _role_root
from tests.test_native_bunshin_role_root import WIRE_SHAPES, _spec


class _ProviderServer(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, address: tuple[str, int]) -> None:
        self.seen: list[dict[str, Any]] = []
        self.replies: list[tuple[int, dict[str, str], list[bytes], float]] = []
        super().__init__(address, _Provider)


class _Provider(BaseHTTPRequestHandler):
    """A provider that keeps what it was asked and answers from a script, chunk by chunk."""

    protocol_version = "HTTP/1.1"

    def do_POST(self) -> None:
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length else b""
        server = cast(_ProviderServer, self.server)
        server.seen.append({"method": self.command, "path": self.path, "headers": {name.lower(): value for name, value in self.headers.items()}, "body": raw})
        status, headers, chunks, gap = server.replies.pop(0)
        self.send_response(status)
        for name, value in headers.items():
            self.send_header(name, value)
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        for chunk in chunks:
            self.wfile.write(b"%x\r\n" % len(chunk) + chunk + b"\r\n")
            self.wfile.flush()
            if gap:
                time.sleep(gap)
        self.wfile.write(b"0\r\n\r\n")
        self.wfile.flush()

    def log_message(self, format: str, *args: Any) -> None:
        return


def _provider() -> tuple[_ProviderServer, str]:
    server = _ProviderServer(("127.0.0.1", 0))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, f"http://127.0.0.1:{server.server_address[1]}/v1"


class _UnixConnection(http.client.HTTPConnection):
    def __init__(self, path: Path, timeout: float = 10) -> None:
        super().__init__("localhost", timeout=timeout)
        self._path = str(path)

    def connect(self) -> None:
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(self.timeout)
        self.sock.connect(self._path)


def _entry_connection(front: ModelFront) -> http.client.HTTPConnection:
    if front.socket_path is not None:
        return _UnixConnection(front.socket_path)
    host, _, port = front.url.removeprefix("http://").rpartition(":")
    return http.client.HTTPConnection(host, int(port), timeout=10)


JSON_HEADERS = {"Content-Type": "application/json"}


def _diagnostics(stderr: str) -> list[dict[str, Any]]:
    """Parse the diagnostic lines a failed resident writes to stderr."""
    events = []
    for line in stderr.splitlines():
        assert line.startswith("pal-diag "), stderr
        events.append(json.loads(line[len("pal-diag "):]))
    return events


@pytest.mark.parametrize(("shape", "path"), [
    ("openai_completion", "/chat/completions"), ("openai_response", "/responses"),
    ("openai_response", "/responses/compact"), ("gemini_interactions", "/interactions?alt=sse"),
    ("anthropic_messages", "/messages"), ("anthropic_messages", "/messages/count_tokens"),
])
def test_host_model_grant_checks_wire_action_and_model_before_forwarding(shape, path):
    from urllib.parse import urlsplit
    allow = model_admission(_spec(shape, model_id="chosen"))
    value = b'{"model":"chosen"}'
    assert allow("POST", urlsplit(path), value)
    assert not allow("GET", urlsplit(path), value)
    for other in ("/files", "/v1/accounts", "//example.invalid/messages", "/responses/../files",
                  "/chat/completions?key=unrelated", "/messages#fragment"):
        assert not allow("POST", urlsplit(other), value)
    for invalid in (b'{"model":"different"}', b'{"model":"chosen","model":"chosen"}', None, b"[]", b"{"):
        assert not allow("POST", urlsplit(path), invalid)


def test_gemini_count_grant_checks_both_uri_and_nested_model():
    from urllib.parse import urlsplit
    allow = model_admission(_spec("gemini_interactions", model_id="gemini-3.1"))
    path = urlsplit("/models/gemini-3.1:countTokens")
    valid = b'{"generateContentRequest":{"model":"models/gemini-3.1","contents":[]}}'
    assert allow("POST", path, valid)
    assert not allow("POST", urlsplit("/models/other:countTokens"), valid)
    assert not allow("POST", path, valid.replace(b"gemini-3.1", b"other"))
    assert not allow("POST", path, valid.replace(b"contents", b"model"))
    assert not allow("POST", path, b'{"model":"gemini-3.1"}')
    assert not allow("POST", path, valid[:-1] + b',"model":"other"}')
    assert not model_admission(_spec("openai_response", model_id="gemini-3.1"))("POST", path, valid)


def test_model_grant_preserves_scoped_policy_but_not_private_addresses_or_keys(monkeypatch, tmp_path):
    monkeypatch.syspath_prepend(str(_build()))
    from pal.bunshin.role_authority import ModelAccess
    from pal.bunshin.role_root import RoleModelRefused, accept_model_catalogue, role_endpoint_row
    from pal.plugins.sidecar import rpc

    endpoint = _spec("anthropic_messages", provider="openrouter", model_id="anthropic/claude-opus-5.5",
                     endpoint_id="openrouter-anthropic/claude-opus-5.5",
                     base_url="https://openrouter.ai/api",
                     capabilities_blob={**DECLARATION, "request_instruction_mode": "turn_scoped"})
    private = _spec(base_url="https://proxy.invalid/private", notes="private notes")
    rows = [dict(role_endpoint_row(spec, base_url=spec.base_url, credential_ref="PROVIDER_KEY"),
                 environment_key="private provider key") for spec in (endpoint, private)]
    monkeypatch.setenv("PAL_PLUGIN_STATE", str(tmp_path))
    monkeypatch.setenv("PAL_TASK_MODELS", str(tmp_path))
    authority = ModelAccess()
    database = PalV2Database(tmp_path / "pal.sqlite3")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
    try:
        body = json.dumps({"rows": rows, "settings": {}, "secret_file": str(tmp_path / "secrets.json")})
        assert asyncio.run(authority.operate(rpc.Configure, body)) == b""
        grant = (tmp_path / "access.json").read_text()
        for private_value in ("private provider key", "PROVIDER_KEY", "proxy.invalid", "private notes"):
            assert private_value not in grant
        accept_model_catalogue(tmp_path)
        choice = {"preferred_endpoint_id": endpoint.endpoint_id}
        selected = issue_role_model(tmp_path, choice)
        assert selected.endpoint.base_url == endpoint.base_url
        assert selected.upstream.base_url == "http://pal-model-entry"
        assert selected.upstream.socket_path == tmp_path / "m0.sock"
        assert issue_role_model(tmp_path, {"preferred_endpoint_id": private.endpoint_id}).endpoint.base_url == "http://pal-model-entry"
        monkeypatch.delenv("PAL_TASK_MODELS")
        monkeypatch.setenv("PAL_ROLE_ACCESS", "must not be sent")
        with pytest.raises(RoleModelRefused, match="grant directory"):
            issue_role_model(tmp_path, choice)
    finally:
        database.close()
        asyncio.run(authority.close())


def test_scoped_entry_rejects_malformed_bodies_and_filters_caller_headers():
    upstream, url = _provider()
    upstream.replies.append((200, JSON_HEADERS, [b"{}"], 0))
    front = ModelFront(Upstream(url, {"Authorization": "Bearer upstream"}), allow=model_admission(_spec()))
    front.start()
    try:
        for headers, value, status in (
            ({"Content-Length": "bad"}, b"", 400),
            ({}, b'{"model":"other"}', 403),
            ({"X-Private-Local": "private"}, b'{"model":"openai_completion"}', 200),
        ):
            connection = _entry_connection(front)
            try:
                connection.request("POST", "/chat/completions", body=value, headers={
                    **headers, "Content-Type": "application/json", "Authorization": f"Bearer {front.token}",
                })
                response = connection.getresponse()
                response.read()
                assert response.status == status
            finally:
                connection.close()
        seen, = upstream.seen
        assert seen["headers"]["authorization"] == "Bearer upstream"
        assert "x-private-local" not in seen["headers"]
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()


def test_the_entry_admits_its_token_and_swaps_it_for_the_upstreams_own():
    upstream, url = _provider()
    answer = json.dumps(_text_reply("c-1", "upstream answer")).encode()
    upstream.replies.append((200, {"Content-Type": "application/json"}, [answer[:10], answer[10:]], 0.0))
    front = ModelFront(Upstream(url, headers={"Authorization": "Bearer the managers own", "x-api-key": "the providers key"}))
    front.start()
    body = json.dumps({"model": "offline", "messages": [{"role": "user", "content": "through"}], "metadata": "é"}).encode()
    try:
        connection = _entry_connection(front)
        connection.request(
            "POST", "/chat/completions?api-version=3", body=body,
            headers={"Content-Type": "application/json", "Authorization": f"Bearer {front.token}", "x-api-key": front.token, "Accept": "text/plain"},
        )
        response = connection.getresponse()
        relayed = response.read()
        connection.close()
        assert (response.status, relayed) == (200, answer)
        assert response.getheader("Content-Type") == "application/json"
        assert len(front.exchanges) == 1
        exchange = front.exchanges[0]
        assert (exchange.method, exchange.path, exchange.status, exchange.request_bytes, exchange.response_bytes, exchange.failure) == (
            "POST", "/chat/completions", 200, len(body), len(answer), "",
        )
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    assert len(upstream.seen) == 1
    seen = upstream.seen[0]
    assert seen["method"] == "POST" and seen["path"] == "/v1/chat/completions?api-version=3" and seen["body"] == body
    # The role's token is the entry's business; upstream sees the Manager's own credential and the role's content headers.
    assert seen["headers"]["authorization"] == "Bearer the managers own" and seen["headers"]["x-api-key"] == "the providers key"
    assert seen["headers"]["content-type"] == "application/json" and seen["headers"]["accept"] == "text/plain"
    assert front.token not in json.dumps({**seen, "body": seen["body"].decode("utf-8")})


def test_a_credential_shaped_for_another_access_is_admitted_and_its_query_key_dropped():
    upstream, url = _provider()
    answer = json.dumps(_text_reply("c-2", "ok")).encode()
    upstream.replies.extend([(200, JSON_HEADERS, [answer], 0.0)] * 2)
    front = ModelFront(Upstream(url))
    front.start()
    try:
        for headers, query in (
            ({"x-goog-api-key": front.token}, f"/models/x:generateContent?key={front.token}&alt=sse"),
            ({"Authorization": front.token}, "/v1/messages"),
        ):
            connection = _entry_connection(front)
            connection.request("POST", query, body=b"{}", headers={**headers, "Content-Type": "application/json"})
            response = connection.getresponse()
            assert (response.status, response.read()) == (200, answer)
            connection.close()
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    assert [seen["path"] for seen in upstream.seen] == ["/v1/models/x:generateContent?alt=sse", "/v1/v1/messages"]
    assert all(front.token not in json.dumps({**seen, "body": seen["body"].decode("utf-8")}) for seen in upstream.seen)


def test_without_the_token_the_entry_refuses_and_the_upstream_is_not_asked():
    upstream, url = _provider()
    front = ModelFront(Upstream(url), token="the-role-token")
    front.start()
    try:
        connection = _entry_connection(front)
        connection.request("POST", "/chat/completions", body=b"{}", headers={"Authorization": "Bearer another-token", "Content-Type": "application/json"})
        response = connection.getresponse()
        refused = response.read()
        connection.close()
        assert response.status == 401 and json.loads(refused)["error"]["type"] == "role_model_entry"
        assert [(exchange.status, exchange.failure) for exchange in front.exchanges] == [(401, "refused credential")]
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    assert upstream.seen == []


def test_a_streamed_response_arrives_as_it_comes():
    upstream, url = _provider()
    chunks = [b'data: {"choices":[{"delta":{"content":"one"}}]}\n\n', b'data: {"choices":[{"delta":{"content":"two"}}]}\n\n', b"data: [DONE]\n\n"]
    upstream.replies.append((200, {"Content-Type": "text/event-stream"}, chunks, 0.4))
    front = ModelFront(Upstream(url))
    front.start()
    try:
        connection = _entry_connection(front)
        connection.request("POST", "/chat/completions", body=b"{}", headers={"Authorization": f"Bearer {front.token}", "Content-Type": "application/json"})
        response = connection.getresponse()
        arrived = []
        while True:
            piece = response.read1(65536)
            if not piece:
                break
            arrived.append((time.monotonic(), piece))
        connection.close()
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    assert b"".join(piece for _, piece in arrived) == b"".join(chunks)
    # The last chunk leaves the provider 0.8 s after the first: none of them waited for the end.
    assert arrived[-1][0] - arrived[0][0] >= 0.7
    assert len(arrived) >= 2 and front.exchanges[-1].failure == ""


def test_the_entry_can_be_a_socket_file_a_sandbox_can_bind():
    upstream, url = _provider()
    answer = json.dumps(_text_reply("c-3", "by the socket")).encode()
    upstream.replies.append((200, JSON_HEADERS, [answer], 0.0))
    # macOS limits AF_UNIX addresses to 104 bytes; keep the temporary root short.
    with tempfile.TemporaryDirectory(prefix="pal-mf-", dir="/tmp") as temp_dir:
        path = Path(temp_dir) / "role-root" / "model.sock"
        path.parent.mkdir(mode=0o700)
        front = ModelFront(Upstream(url), socket_path=path)
        front.start()
        try:
            assert front.url == "http://pal-model-entry" and front.socket_path == path
            assert path.stat().st_mode & 0o777 == 0o600
            connection = _entry_connection(front)
            connection.request("POST", "/chat/completions", body=b"{}", headers={"Authorization": f"Bearer {front.token}", "Content-Type": "application/json"})
            response = connection.getresponse()
            assert (response.status, response.read()) == (200, answer)
            connection.close()
        finally:
            front.close()
            upstream.shutdown()
            upstream.server_close()
        assert not path.exists() and upstream.seen[0]["path"] == "/v1/chat/completions"
        assert front.exchanges[-1].peer == "socket"


def test_an_unreachable_upstream_is_a_502_and_is_recorded():
    closed = socket.socket()
    closed.bind(("127.0.0.1", 0))
    dead_port = closed.getsockname()[1]
    closed.close()
    front = ModelFront(Upstream(f"http://127.0.0.1:{dead_port}/v1"))
    front.start()
    try:
        connection = _entry_connection(front)
        connection.request("POST", "/chat/completions", body=b"{}", headers={"Authorization": f"Bearer {front.token}", "Content-Type": "application/json"})
        response = connection.getresponse()
        refused = response.read()
        connection.close()
        assert response.status == 502 and json.loads(refused)["error"]["message"].endswith("ConnectionRefusedError")
        assert [(exchange.status, exchange.failure.startswith("ConnectionRefusedError")) for exchange in front.exchanges] == [(0, True)]
    finally:
        front.close()
    with pytest.raises(ValueError, match="base_url"):
        ModelFront(Upstream("file:///v1"))


def test_a_file_that_is_not_a_socket_is_never_removed(tmp_path):
    (tmp_path / "model.sock").write_text("not a socket", encoding="utf-8")
    with pytest.raises(FileExistsError, match="is not a socket"):
        ModelFront(Upstream("http://127.0.0.1:1/v1"), socket_path=tmp_path / "model.sock")
    assert (tmp_path / "model.sock").read_text(encoding="utf-8") == "not a socket"


def _role_on(front: ModelFront, tmp_path: Path, *, credential: str, endpoint: LLMEndpointSpec | None = None) -> NativeRoleProcess:
    """The role resident on a private root whose only model is the entry, holding ``credential``."""
    root, socket_path = _role_root(tmp_path, front.url, endpoint=endpoint)
    command = role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path)
    role = NativeRoleProcess(command, environment={**_edge_environment(), "PAL_SYNTHETIC_HOST_KEY": credential})
    role.start()
    return role


def test_the_roles_resident_reaches_its_model_through_the_entry(tmp_path):
    upstream, url = _provider()
    answer = json.dumps(_text_reply("c-4", "Answered through the entry.")).encode()
    upstream.replies.append((200, JSON_HEADERS, [answer], 0.0))
    front = ModelFront(Upstream(url, headers={"Authorization": "Bearer the managers own"}))
    front.start()
    try:
        role = _role_on(front, tmp_path, credential=front.token)
        frames = role.submit("say it through the entry", request_id="role-1")
        status, stderr = role.close()
        assert (status, stderr) == (0, ""), (status, stderr)
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    events = role_events(frames, IDENTITY)
    assert events[-1]["payload"]["status"] == "completed" and events[-1]["payload"]["user_feedback"] == "Answered through the entry."
    assert [(exchange.method, exchange.path, exchange.status, exchange.failure) for exchange in front.exchanges] == [("POST", "/chat/completions", 200, "")]
    assert len(upstream.seen) == 1
    seen = upstream.seen[0]
    assert seen["path"] == "/v1/chat/completions" and seen["headers"]["authorization"] == "Bearer the managers own"
    assert front.token not in json.dumps({**seen, "body": seen["body"].decode("utf-8")})
    asked = json.loads(seen["body"])
    assert asked["model"] == "offline" and "say it through the entry" in seen["body"].decode()


def test_the_roles_tool_round_goes_through_the_entry_on_its_kept_connection(tmp_path):
    upstream, url = _provider()
    upstream.replies.extend([
        (200, JSON_HEADERS, [json.dumps(_tool_calls_reply("r1", [("r-search", "call_tool", {"alias": "search_skills", "arguments": {"query": "deploy"}})])).encode()], 0.0),
        (200, JSON_HEADERS, [json.dumps(_text_reply("r2", "Tool round through the entry.")).encode()], 0.0),
    ])
    front = ModelFront(Upstream(url, headers={"Authorization": "Bearer the managers own"}))
    front.start()
    try:
        role = _role_on(front, tmp_path, credential=front.token)
        frames = role.submit("look up the deploy checks skill and use it", request_id="role-1")
        status, stderr = role.close()
        assert (status, stderr) == (0, ""), (status, stderr)
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    events = role_events(frames, IDENTITY)
    assert events[-1]["payload"]["status"] == "completed" and events[-1]["payload"]["user_feedback"] == "Tool round through the entry."
    # One turn, two model requests, both on the connection the resident kept; the second carries the tool result.
    assert [(exchange.path, exchange.status, exchange.failure) for exchange in front.exchanges] == [("/chat/completions", 200, "")] * 2
    assert len({exchange.peer for exchange in front.exchanges}) == 1
    assert len(upstream.seen) == 2
    second = upstream.seen[1]["body"].decode()
    assert "Skill search:" in second and "deploy-checks" in second
    assert [seen["headers"]["authorization"] for seen in upstream.seen] == ["Bearer the managers own"] * 2


def test_the_roles_resident_carries_its_model_http_over_a_socket_file(tmp_path):
    # The sandbox shares no loopback with its host: the entry is a file inside the role root, and the
    # resident's dumb transport is told so once, by the bridge that launches it. The URL's host is only a name.
    upstream, url = _provider()
    answer = json.dumps(_text_reply("c-5", "Answered over the socket file.")).encode()
    upstream.replies.append((200, JSON_HEADERS, [answer], 0.0))
    root, socket_path = _role_root(tmp_path, "http://pal-model-entry")
    entry = root / "model-entry.sock"
    front = ModelFront(Upstream(url, headers={"Authorization": "Bearer the managers own"}), socket_path=entry)
    front.start()
    try:
        command = role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path)
        role = NativeRoleProcess(command, environment={
            **_edge_environment(), "PAL_SYNTHETIC_HOST_KEY": front.token, "PAL_NATIVE_MODEL_ENTRY_SOCKET": str(entry),
        })
        role.start()
        frames = role.submit("say it over the file", request_id="role-1")
        status, stderr = role.close()
        assert (status, stderr) == (0, ""), (status, stderr)
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    events = role_events(frames, IDENTITY)
    assert events[-1]["payload"]["status"] == "completed" and events[-1]["payload"]["user_feedback"] == "Answered over the socket file."
    assert [(exchange.path, exchange.status, exchange.peer) for exchange in front.exchanges] == [("/chat/completions", 200, "socket")]
    assert upstream.seen[0]["path"] == "/v1/chat/completions" and upstream.seen[0]["headers"]["authorization"] == "Bearer the managers own"


def test_a_resident_told_a_socket_that_cannot_be_dialed_refuses_the_model(tmp_path):
    upstream, url = _provider()
    front = ModelFront(Upstream(url))
    front.start()
    try:
        root, socket_path = _role_root(tmp_path, front.url)
        command = role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path)
        # A relative path is not a socket anyone can dial: the mount is refused, the URL's host is not tried.
        role = NativeRoleProcess(command, environment={**_edge_environment(), "PAL_SYNTHETIC_HOST_KEY": front.token, "PAL_NATIVE_MODEL_ENTRY_SOCKET": "relative.sock"})
        role.start()
        frames = role.submit("say it anywhere", request_id="role-1")
        status, stderr = role.close()
        assert status == 0, stderr
        diagnostics = _diagnostics(stderr)
        assert all(d["event"] == "model_operation_failed" and d["diagnostic_only"] is True
                   and d["model_kind"] == diagnostics[-1]["failure"]["model_kind"] for d in diagnostics[:-1]), diagnostics
        diagnostic = diagnostics[-1]
        assert diagnostic["event"] == "turn_failed" and diagnostic["failure"]["code"] == 6
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    assert frames[-1]["type"] == "error", frames
    assert role_events(frames, IDENTITY)[-1]["payload"]["status"] == "failed"
    # Neither the entry nor the upstream was reached: there was no pool to fall back with.
    assert front.exchanges == [] and upstream.seen == []


def _sandboxed(command: NativeRoleCommand, root: Path) -> NativeRoleCommand:
    """The launch line under the Bunshin sandbox's own network-less base: the role root bound in, nothing else writable."""
    bwrap = shutil.which("bwrap")
    if not bwrap:
        pytest.skip("bubblewrap is required for a sandboxed role")
    args = _python_sandbox(bwrap, ["--tmpfs", "/tmp"])
    # The build and the test interpreter may both live outside the checkout.
    _bind_installed_language(args, NativeRoleSandbox(
        root=root, binary=Path(command.argv[0]), python=Path(sys.executable), language_paths=_language_paths(),
    ))
    for path in _python_dependency_paths():
        append_bind_path(args, Path(path), read_only=True)
    # The base already starts with the bwrap executable itself.
    return NativeRoleCommand(argv=(*args, "--", *command.argv), socket_path=command.socket_path)


def test_a_sandboxed_role_has_no_loopback_in_common_and_reaches_its_entry_as_a_file(tmp_path):
    upstream, url = _provider()
    upstream.replies.append((200, JSON_HEADERS, [json.dumps(_text_reply("c-6", "From inside the sandbox.")).encode()], 0.0))
    root, socket_path = _role_root(tmp_path, "http://pal-model-entry")
    entry = root / "model-entry.sock"
    # The entry is placed after the root exists, as the harness that prepares a role root would.
    front = ModelFront(Upstream(url), socket_path=entry)
    front.start()
    try:
        role = NativeRoleProcess(
            _sandboxed(role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path), root),
            environment={**_edge_environment(), "PAL_SYNTHETIC_HOST_KEY": front.token, "PAL_NATIVE_MODEL_ENTRY_SOCKET": str(entry)},
        )
        role.start()
        frames = role.submit("from inside the sandbox", request_id="role-1")
        assert role.close() == (0, "")
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    events = role_events(frames, IDENTITY)
    assert events[-1]["payload"]["status"] == "completed" and events[-1]["payload"]["user_feedback"] == "From inside the sandbox."
    assert [(exchange.path, exchange.status, exchange.peer) for exchange in front.exchanges] == [("/chat/completions", 200, "socket")]


def test_a_sandboxed_role_without_its_entry_cannot_reach_the_hosts_loopback(tmp_path):
    upstream, url = _provider()
    loopback = ModelFront(Upstream(url))
    loopback.start()
    try:
        # A socket address holds 107 bytes: the root stays short enough for the resident's own control socket.
        (tmp_path / "lo").mkdir()
        root, socket_path = _role_root(tmp_path / "lo", loopback.url)
        environment = {**_edge_environment(), "PAL_SYNTHETIC_HOST_KEY": loopback.token}
        environment.pop("PAL_NATIVE_MODEL_ENTRY_SOCKET", None)
        role = NativeRoleProcess(
            _sandboxed(role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path), root),
            environment=environment,
        )
        role.start()
        frames = role.submit("to the host's loopback", request_id="role-1")
        status, stderr = role.close()
        assert status == 0, stderr
        diagnostics = _diagnostics(stderr)
        assert all(d["event"] == "model_operation_failed" and d["diagnostic_only"] is True
                   and d["model_kind"] == diagnostics[-1]["failure"]["model_kind"] for d in diagnostics[:-1]), diagnostics
        diagnostic = diagnostics[-1]
        assert diagnostic["event"] == "turn_failed" and diagnostic["failure"]["code"] == 6
        assert diagnostic["failure"]["model_kind"] == 4
    finally:
        loopback.close()
        upstream.shutdown()
        upstream.server_close()
    assert frames[-1]["type"] == "error", frames
    # The host's entry never heard of it, and the provider behind it neither.
    assert loopback.exchanges == [] and upstream.seen == []


# What each shape's provider answers with, the smallest reply the shape decodes (the retry-policy fixture's own).
ANSWERS = {
    "openai_completion": {"id": "fixture", "model": "openai_completion", "choices": [{"message": {"role": "assistant", "content": "ok"}, "finish_reason": "stop"}],
                          "usage": {"prompt_tokens": 10, "completion_tokens": 1}},
    "openai_response": {"id": "fixture", "model": "openai_response", "status": "completed", "output": [{"type": "message", "role": "assistant",
                          "content": [{"type": "output_text", "text": "ok"}]}], "usage": {"input_tokens": 10, "output_tokens": 1}},
    "anthropic_messages": {"id": "fixture", "model": "anthropic_messages", "type": "message", "role": "assistant", "content": [{"type": "text", "text": "ok"}],
                           "stop_reason": "end_turn", "usage": {"input_tokens": 10, "output_tokens": 1}},
    "gemini_interactions": {"id": "fixture", "model": "gemini_interactions", "status": "completed", "steps": [{"type": "model_output",
                            "content": [{"type": "text", "text": "ok"}]}], "usage": {"total_input_tokens": 10, "total_output_tokens": 1}},
}
# The header each shape's provider takes its key in.
CARRIERS = {"openai_completion": "authorization", "openai_response": "authorization", "anthropic_messages": "x-api-key", "gemini_interactions": "x-goog-api-key"}
# The capabilities a shape's endpoint carries beside the fixture's model declaration.
CAPABILITIES = {"gemini_interactions": {**DECLARATION, "continuation_mode": "full"}}


@pytest.mark.parametrize(("wire_shape", "origin", "model_id", "options"), [
    ("openai_response", "https://api.openai.com/v1", "gpt-test", {"compaction_strategy": "openai_responses"}),
    ("gemini_interactions", "https://generativelanguage.googleapis.com/v1beta", "gemini-test", {"continuation_mode": "full"}),
    ("anthropic_messages", "https://openrouter.ai/api", "anthropic/claude-opus-5.5", {"request_instruction_mode": "turn_scoped"}),
])
def test_role_strategy_sees_policy_origin_and_transport_uses_only_entry(tmp_path, wire_shape, origin, model_id, options):
    from pal.bunshin.ipc import MODEL_ENTRY_SOCKET_ENV, MODEL_POLICY_ORIGIN_ENV, ROLE_MODEL_TOKEN_ENV
    capabilities = {**DECLARATION, **options}
    if wire_shape != "anthropic_messages":
        capabilities["strategy_options"] = {"count_input": True}
    endpoint = _spec(wire_shape, endpoint_id=f"fixture-{model_id}", model_id=model_id, base_url=origin, capabilities_blob=capabilities)
    root, socket_path = _role_root(tmp_path, "http://pal-model-entry", endpoint=endpoint)
    with sqlite3.connect(root / "pal.sqlite3") as db:
        db.execute("UPDATE llm_endpoints SET credential_ref=?", (ROLE_MODEL_TOKEN_ENV,))
    entry = root / "model-entry.sock"
    upstream, url = _provider()
    if wire_shape != "anthropic_messages":
        count = b'{"totalTokens":10}' if wire_shape == "gemini_interactions" else b'{"input_tokens":10}'
        upstream.replies.append((200, JSON_HEADERS, [count], 0.0))
    reply = {**ANSWERS[wire_shape], "model": model_id}
    upstream.replies.append((200, JSON_HEADERS, [json.dumps(reply).encode()], 0.0))
    front = ModelFront(Upstream(url, headers={"Authorization": "Bearer upstream"}), socket_path=entry,
                       allow=model_admission(endpoint))
    front.start()
    try:
        command = role_command(_build() / "pal-native", root, python=Path(sys.executable),
                               language_paths=_language_paths(), socket_path=socket_path)
        role = NativeRoleProcess(command, environment={
            **_edge_environment(), ROLE_MODEL_TOKEN_ENV: front.token, MODEL_ENTRY_SOCKET_ENV: str(entry),
            MODEL_POLICY_ORIGIN_ENV: origin,
        })
        role.start()
        frames = role.submit("say it over the file", request_id="role-1")
        assert role.close() == (0, "")
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    assert role_events(frames, IDENTITY)[-1]["payload"]["user_feedback"] == "ok", frames
    assert len(upstream.seen) == (1 if wire_shape == "anthropic_messages" else 2)
    assert all(request["headers"]["authorization"] == "Bearer upstream" for request in upstream.seen)
    assert all(front.token not in str(request) for request in upstream.seen)
    if wire_shape == "gemini_interactions":
        assert upstream.seen[0]["path"] == "/v1/models/gemini-test:countTokens"
        assert all("api-revision" in request["headers"] for request in upstream.seen)


@pytest.mark.parametrize("wire_shape", WIRE_SHAPES)
def test_the_roles_endpoint_is_one_of_the_managers_readdressed_to_the_entry(tmp_path, wire_shape):
    upstream, url = _provider()
    upstream.replies.append((200, JSON_HEADERS, [json.dumps(ANSWERS[wire_shape]).encode()], 0.0))
    # The Manager's endpoint is the fixture provider, addressed where it is. A Gemini endpoint declares
    # its continuation whole; without that, the binding policy wants a continuation image the fixture
    # declaration does not mount, and refuses the endpoint.
    spec = _spec(wire_shape, base_url=url, capabilities_blob=CAPABILITIES.get(wire_shape, DECLARATION))
    front = ModelFront(upstream_for(spec, "the managers key"))
    front.start()
    try:
        role = _role_on(front, tmp_path, credential=front.token, endpoint=spec)
        frames = role.submit(f"say it for {wire_shape}", request_id="role-1")
        status, stderr = role.close()
        assert (status, stderr) == (0, ""), (status, stderr)
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    events = role_events(frames, IDENTITY)
    assert events[-1]["payload"]["status"] == "completed" and events[-1]["payload"]["user_feedback"] == "ok", frames
    assert [(exchange.method, exchange.status, exchange.failure) for exchange in front.exchanges] == [("POST", 200, "")]
    assert len(upstream.seen) == 1
    seen = upstream.seen[0]
    # The provider sees the Manager's key in the carrier its shape uses; the role's token never leaves the entry.
    expected = "Bearer the managers key" if CARRIERS[wire_shape] == "authorization" else "the managers key"
    assert seen["headers"][CARRIERS[wire_shape]] == expected
    assert front.token not in json.dumps({**seen, "body": seen["body"].decode("utf-8")})
    assert f"say it for {wire_shape}" in seen["body"].decode("utf-8")


def test_a_role_gets_its_model_as_the_manager_issues_it(tmp_path, monkeypatch):
    monkeypatch.delenv("FIXTURE_KEY", raising=False)
    # The Manager's own tables and secret store, on a private runtime root.
    database = PalV2Database(tmp_path / "manager.sqlite3")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
    upstream, url = _provider()
    try:
        upstream.replies.append((200, JSON_HEADERS, [json.dumps(ANSWERS["openai_response"]).encode()], 0.0))
        # One of the Manager's endpoints, as its repository validates it; the fixture provider is where it lives.
        LLMEndpointRepository().upsert(
            provider="openai", model_id="coder", wire_shape="openai_response", base_url=url, auth_kind="api_key_ref", credential_ref="FIXTURE_KEY",
            thinking_levels_blob=["off"], default_thinking_level="off", capabilities_blob=DECLARATION,
        )
        RuntimeSettingRepository().set_active_llm_endpoint_id("openai-coder")
        EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("FIXTURE_KEY"), "the managers key")
        issued = issue_role_model(tmp_path, {})
        front = ModelFront(issued.upstream)
        front.start()
        try:
            role = _role_on(front, tmp_path, credential=front.token, endpoint=issued.endpoint)
            frames = role.submit("issued by the Manager", request_id="role-1")
            assert role.close() == (0, "")
        finally:
            front.close()
            upstream.shutdown()
            upstream.server_close()
    finally:
        database.close()
    assert issued.endpoint.endpoint_id == "openai-coder"
    assert role_events(frames, IDENTITY)[-1]["payload"]["user_feedback"] == "ok"
    assert upstream.seen[0]["headers"]["authorization"] == "Bearer the managers key"
    assert front.token not in json.dumps({**upstream.seen[0], "body": upstream.seen[0]["body"].decode("utf-8")})


def test_the_roles_resident_with_another_credential_never_reaches_the_upstream(tmp_path):
    upstream, url = _provider()
    front = ModelFront(Upstream(url))
    front.start()
    try:
        role = _role_on(front, tmp_path, credential="a-key-nobody-issued")
        frames = role.submit("say it through the entry", request_id="role-1")
        status, stderr = role.close()
        assert status == 0, stderr
        diagnostics = _diagnostics(stderr)
        assert all(d["event"] == "model_operation_failed" and d["diagnostic_only"] is True
                   and d["model_kind"] == diagnostics[-1]["failure"]["model_kind"] for d in diagnostics[:-1]), diagnostics
        diagnostic = diagnostics[-1]
        assert diagnostic["event"] == "turn_failed" and diagnostic["failure"]["code"] == 6
        assert diagnostic["failure"]["model_kind"] == 5 and diagnostic["failure"]["http_status"] == 401
    finally:
        front.close()
        upstream.shutdown()
        upstream.server_close()
    assert frames[-1]["type"] == "error", frames
    assert role_events(frames, IDENTITY)[-1]["payload"]["status"] == "failed"
    assert upstream.seen == []
    assert all(exchange.status == 401 for exchange in front.exchanges) and front.exchanges
