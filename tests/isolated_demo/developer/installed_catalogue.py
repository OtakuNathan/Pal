"""Exercise installed pal run with a private Linux network namespace and synthetic TLS peers."""
from __future__ import annotations

import argparse
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import re
import socket
import ssl
import sqlite3
import subprocess
import sys
import traceback
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit

from websockets.exceptions import ConnectionClosed
from websockets.sync.server import serve

from pal.llm.secret_store import EncryptedFileSecretStore
from tests.test_native_subscription_access_loopback import tls_fixture
from tests.test_chatgpt_subscription import seed
from tests.test_chatgpt_websocket import _completed
from scripts.check_native_catalogue import enabled_declarations, preview
from tests.native_service_fixture import installed_services
from tests.isolated_demo.developer.test_native_active_tools import _send_socket_turn
from tests.isolated_demo.developer.test_native_dialogue_shape_stream import ROUTES, stream


MALFORMED_TURN = 3


def replay(row, root, tls):
    subscription = (row["transport"], row["auth_kind"]) == ("websocket", "oauth")
    if not subscription and (row["transport"], row["auth_kind"]) != ("http", "api_key_ref"):
        raise ValueError("unknown transport")
    assert row["supports_streaming"]
    item = preview(row)
    shape = item["wire_shape"]
    route = ROUTES[shape].removeprefix("/v1")
    if subscription:
        seed(EncryptedFileSecretStore(root / "secrets.json"))
    model = item["model_id"]
    effort = next((level for level in item["thinking_levels_blob"] if level != item["default_thinking_level"]), None)
    starts = []
    failures = []

    def configure(db):
        # Only synthetic credentials are available in the private child.
        if subscription:
            db.execute("UPDATE llm_endpoints SET transport='websocket', auth_kind='oauth', credential_ref=?",
                       (item["credential_ref"],))
        db.execute("UPDATE pal_runtime_settings SET setting_value=? WHERE setting_key='active_llm_endpoint_id'",
                   (item["endpoint_id"],))
        db.execute("""UPDATE llm_endpoints SET endpoint_id=?, provider=?, model_id=?, wire_shape=?,
                   context_window=?, max_output_tokens=?, thinking_levels_blob=?,
                   default_thinking_level=?, supports_tools=?, supports_streaming=1,
                   supports_vision=?, input_modalities_blob=?, output_modalities_blob=?,
                   capabilities_blob=?""", (
            item["endpoint_id"], item["provider"], model, shape, item["context_window"], item["max_output_tokens"],
            json.dumps(item["thinking_levels_blob"]), item["default_thinking_level"],
            item["supports_tools"], item["supports_vision"], json.dumps(item["input_modalities_blob"]),
            json.dumps(item["output_modalities_blob"]), json.dumps(item["capabilities_blob"]),
        ))

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if not any(self.headers.get(name) == key for name, key in (
                ("Authorization", "Bearer private-fixture-key"), ("x-api-key", "private-fixture-key"),
                ("x-goog-api-key", "private-fixture-key"),
            )):
                failures.append("credential")
            if self.path.endswith(("/input_tokens", "/count_tokens")) or "countTokens" in self.path:
                payload = b'{"input_tokens":20,"totalTokens":20}'
                kind = "application/json"
            else:
                if not self.path.endswith(route) or body.get("model") != model or not body.get("stream"):
                    failures.append("route or stream mismatch")
                starts.append(body)
                number = len(starts)
                payload = b"".join(stream(shape, number, malformed_turn=MALFORMED_TURN)).replace(b'"offline"', json.dumps(model).encode())
                kind = "text/event-stream"
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    def exchange(ws):
        if ws.request.headers.get("Authorization") != "Bearer access-old":
            failures.append("credential")
        try:
            for message in ws:
                request = json.loads(message)
                if request.get("model") != model:
                    failures.append("model")
                starts.append(request)
                n = len(starts)
                if n == MALFORMED_TURN:
                    ws.send("not json")
                    continue
                event = _completed()
                event["response"].update(id=f"fixture-{n}", model=model)
                event["response"]["output"][0]["content"][0]["text"] = f"answer-{n} 继续-{n}"
                ws.send(json.dumps(event))
        except ConnectionClosed:
            return

    if subscription:
        server = serve(exchange, "127.0.0.1", 443, ssl=tls, close_timeout=0.3)
    else:
        server = ThreadingHTTPServer(("127.0.0.1", 443), Handler)
        server.socket = tls.wrap_socket(server.socket, server_side=True)
    with server:
        worker = Thread(target=server.serve_forever, kwargs={} if subscription else {"poll_interval": 0.05}, daemon=True)
        worker.start()
        try:
            url = item["base_url"]
            for restart, turns in ((False, (1, 2, 3, 4)), (True, (5,))):
                with installed_services(root, url, public_cli=True, restart=restart,
                                        endpoint_fixture=configure):
                    for n in turns:
                        if n == 2 and effort:
                            control = _send_socket_turn(root / "pal.sock", "/think " + effort, "think")
                            assert control[-1]["type"] == "done", "think failed"
                            assert len(starts) == 1, "control submitted a request"
                        question = f"fixture-question-{n}"
                        frames = _send_socket_turn(root / "pal.sock", question, f"req-{n}")
                        assert not failures and len(starts) == n, ("submission", n, len(starts), failures)
                        current = json.dumps(starts[-1])
                        assert question in current, ("user input", n)
                        if n == MALFORMED_TURN:
                            assert frames[-1]["type"] == "error", ("malformed stream", n)
                        else:
                            assert frames[-1]["type"] == "llm_done", ("terminal", n)
                            text = "".join(f["text"] for f in frames if f["type"] == "text_delta")
                            assert text == f"answer-{n} 继续-{n}", ("answer", n)
                        if n == 2:
                            if "previous_interaction_id" in starts[-1]:
                                assert shape == "gemini_interactions" and starts[-1]["previous_interaction_id"] == "generation-1"
                            elif "previous_response_id" in starts[-1]:
                                assert subscription and starts[-1]["previous_response_id"] == "fixture-1"
                            else:
                                assert "fixture-question-1" in current and "answer-1 " in current, "think history"
                        if n > MALFORMED_TURN:
                            assert f"answer-{MALFORMED_TURN} " not in current, ("uncommitted preview", n)
                        if n == 5:
                            assert "fixture-question-4" in current and "answer-4 " in current, "restore"
                if effort:
                    with closing(sqlite3.connect(root / "pal.sqlite3")) as db:
                        setting = db.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?",
                                             ("think_level:" + item["endpoint_id"],)).fetchone()
                        assert setting == (effort,), "persisted effort"
        finally:
            server.shutdown()
            worker.join()
    assert len(starts) == 5 and not failures, "unexpected extra submission"
    return effort is not None


def isolated():
    if not __debug__ or socket.if_nameindex() != [(1, "lo")]:
        raise RuntimeError("requires isolated loopback and Python assertions")
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain("/etc/ssl/certs/ca-certificates.crt", "/tmp/fixture-key.pem")
    rows = json.load(sys.stdin)
    passed = changed = 0
    for index, row in enumerate(rows, 1):
        with TemporaryDirectory(prefix="pc-") as work:
            try:
                changed += int(replay(row, Path(work), tls))
            except Exception as error:
                frame = traceback.extract_tb(error.__traceback__)[-1]
                print("FAIL", index, row["wire_shape"], type(error).__name__,
                      Path(frame.filename).name, frame.lineno, flush=True)
            else:
                passed += 1
    print(f"Installed catalogue preview {passed}/{len(rows)}, think changes {changed}, submissions {5 * passed}")
    return int(not rows or passed != len(rows))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-root", type=Path, required=True)
    parser.add_argument("--prefix", type=Path, required=True)
    args = parser.parse_args()
    rows = enabled_declarations(args.runtime_root)
    for row in rows:
        row.pop("notes", None)
        row.pop("display_name", None)
    hosts = set()
    for row in rows:
        url = urlsplit(row["base_url"])
        if (url.scheme != "https" or url.port not in (None, 443) or url.username is not None
                or url.query or url.fragment or not re.fullmatch(r"[a-z0-9.-]+", url.hostname or "")):
            raise ValueError("expected a plain HTTPS endpoint")
        hosts.add(url.hostname)
    with TemporaryDirectory(prefix="pc-tls-") as work:
        root = Path(work)
        _, pem = tls_fixture(root, sorted(hosts))
        (root / "hosts").write_text("127.0.0.1 localhost " + " ".join(sorted(hosts)) + "\n")
        # Namespace-local uid 0 only for port 443. No host namespace
        # capability, external network, system trust or DNS changes.
        command = [
            "bwrap", "--unshare-user", "--uid", "0", "--gid", "0", "--unshare-net",
            "--cap-add", "CAP_NET_BIND_SERVICE", "--die-with-parent", "--ro-bind", "/", "/",
            "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp", "--ro-bind", root / "hosts", "/etc/hosts",
            "--ro-bind", pem, "/etc/ssl/certs/ca-certificates.crt",
            "--ro-bind", root / "fixture-key.pem", "/tmp/fixture-key.pem",
            "--chdir", "/tmp", "--", sys.executable, "-c",
            "from tests.isolated_demo.developer.installed_catalogue import isolated; raise SystemExit(isolated())",
        ]
        checkout = Path(__file__).resolve().parents[3]
        env = {"PATH": os.defpath, "HOME": "/tmp", "LANG": "C.UTF-8", "PYTHONDONTWRITEBYTECODE": "1",
               "PYTHONPATH": os.pathsep.join((str(checkout), str(checkout / "python"))),
               "PAL_NATIVE_RELEASE_TEST_PREFIX": str(args.prefix.resolve())}
        return subprocess.run(command, input=json.dumps(rows), text=True, env=env, timeout=900).returncode


if __name__ == "__main__":
    raise SystemExit(main())
