"""Compare native request data and decoded rows with the independent legacy client."""
import json
import os
from pathlib import Path
import runpy
import subprocess

import pytest


def test_ollama_codec(tmp_path):
    checkout = Path(__file__).resolve().parents[3]
    core = checkout / "src"
    if driver := os.environ.get("PAL_NATIVE_OLLAMA_CODEC_DRIVER"):
        binary = Path(driver).resolve(strict=True)
    else:
        binary = tmp_path / "codec"
        subprocess.run([
            os.environ.get("CXX", "c++"), "-std=c++20", "-fno-exceptions", "-I", core, "-I", core / "include",
            Path(__file__).with_name("ollama_codec_driver.cpp"), "-o", binary,
        ], check=True)
    reply = {"embeddings": [[1, -2], [.125, 3e-4], [0, 0]]}
    output = subprocess.run([binary], input=json.dumps(reply) + "\n", capture_output=True,
                            text=True, check=True, timeout=10).stdout.splitlines()
    payload = json.loads(output[0])
    vectors = [list(map(float, row.split())) for row in output[1:]]
    assert vectors == reply["embeddings"]
    assert payload == {"model": "bge-m3", "input": ['清单\n"test"', "", "abc\\def"], "keep_alive": "5m"}
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not legacy:
        return
    source = Path(legacy) / "src/pal/memory/embedding.py"
    assert not source.resolve().is_relative_to(checkout / "python")
    client = runpy.run_path(str(source))["OllamaEmbeddingProvider"]()
    calls = []

    def send(method, path, body):
        calls.append((method, path, body))
        if method == "GET":
            return {"models": [{"name": " BGE-M3:latest ", "digest": "pin"}]}
        return reply

    client._request_json = send
    client.expected_model_digest = "pin"
    assert client.embed_documents(payload["input"]) == vectors
    assert calls == [("GET", "/api/tags", None), ("POST", "/api/embed", payload)]
    calls.clear()
    client.expected_model_digest = "stale"
    with pytest.raises(RuntimeError, match="digest"):
        client.embed_documents(payload["input"])
    assert calls == [("GET", "/api/tags", None)]


def test_ollama_loopback_single_completion():
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    import threading

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("requires native HTTP and Lease driver")
    binary = Path(build) / "native_ollama_client_driver"
    if not binary.exists():
        pytest.skip("native_ollama_client_driver not built")
    calls = []

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            calls.append((self.path, None))
            digest = "stale" if "/stale/" in self.path else "pin"
            self.reply({"models": [{"name": "BGE-M3:latest", "digest": digest}]})

        def do_POST(self):
            calls.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            if self.path.startswith("/disconnect/"):
                self.close_connection = True
                return
            self.reply({"embeddings": [[1, 2], [3, -4]]}, 503 if self.path.startswith("/busy/") else 200)

        def reply(self, payload, status=200):
            body = json.dumps(payload).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        worker = threading.Thread(target=server.serve_forever)
        worker.start()
        try:
            base = f"http://127.0.0.1:{server.server_port}"
            payload = {"model": "bge-m3", "keep_alive": "5m", "input": ["中文", "two"]}
            for mode, expected in [("empty", "empty"), ("stale", "digest"), ("plain", "vectors"),
                                   ("pinned", "vectors"), ("busy", "status"), ("disconnect", "transport"),
                                   ("shutdown", "cancelled"), ("fallback", "fallback"), ("remote_only", "remote_only")]:
                calls.clear()
                result = subprocess.run([binary, f"{base}/{mode}", mode], timeout=10, check=True,
                                        capture_output=True, text=True)
                assert result.stdout.splitlines() == [expected], (mode, result.stderr)
                paths = [] if mode in ("empty", "shutdown", "plain") else [(f"/{mode}/api/tags", None)]
                if mode not in ("empty", "shutdown", "stale"):
                    paths.append((f"/{mode}/api/embed", payload))
                if mode in ("fallback", "remote_only"):
                    paths = [(f"/{mode}/stale/api/tags", None)]
                    if mode == "fallback":
                        paths += [("/fallback/good/api/tags", None), ("/fallback/good/api/embed", payload)]
                assert calls == paths
        finally:
            server.shutdown()
            worker.join()
