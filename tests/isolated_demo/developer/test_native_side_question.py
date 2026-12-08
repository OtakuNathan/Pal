"""Actual independent native one-shot human side projection."""
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading

import pytest

from tests.isolated_demo.developer.test_native_bundle_deployment import provider, _seed, _run
from tests.isolated_demo.developer.test_native_endpoint_inspect import app


def test_native_side_questions_do_not_publish_main_history(tmp_path, provider):
    url, requests = provider
    root = tmp_path / "runtime"
    _seed(root, url)
    events = _run(app(), root, '/BTW@Pal cold  side "question"\nfirst main\n/btw warm side question\nsecond main\n/quit\n')
    assert [event["event"] for event in events] == ["ready", "side_reply", "reply", "side_reply", "reply", "closed"], events
    assert events[1]["checkpoint"] is None and events[3]["checkpoint"] is None
    assert events[2]["checkpoint"] == 1 and events[4]["checkpoint"] == 2
    assert [events[i]["text"] for i in (1,2,3,4)] == ["answer 1","answer 2","answer 3","answer 4"]
    assert len(requests) == 4
    bodies = [json.dumps(item,ensure_ascii=False) for item in requests]
    assert 'cold  side' in bodies[0] and 'question' in bodies[0]
    assert 'first main' in bodies[1] and 'cold  side' not in bodies[1] and 'answer 1' not in bodies[1]
    assert 'first main' in bodies[2] and 'answer 2' in bodies[2] and 'warm side question' in bodies[2]
    assert 'second main' in bodies[3] and 'warm side question' not in bodies[3] and 'answer 3' not in bodies[3]
    assert all(not item.get("tools") for item in requests)
    resumed = _run(app(), root, 'third main\n/quit\n')
    assert resumed[0]["restored"] and resumed[0]["checkpoint"] == 2
    assert resumed[1]["checkpoint"] == 3
    body = json.dumps(requests[-1],ensure_ascii=False)
    assert all(text in body for text in ("first main","second main","third main","answer 2","answer 4"))
    assert all(text not in body for text in ("cold  side","warm side question","answer 1","answer 3"))


def test_native_side_only_session_does_not_create_conversation_checkpoint(tmp_path, provider):
    url, requests = provider
    root = tmp_path / "runtime"
    _seed(root, url)
    side = _run(app(), root, '/btw side only\n/quit\n')
    assert [event["event"] for event in side] == ["ready","side_reply","closed"], side
    resumed = _run(app(), root, 'first main\n/quit\n')
    assert not resumed[0]["restored"] and resumed[0]["checkpoint"] == 0
    assert resumed[1]["checkpoint"] == 1
    assert len(requests) == 2
    assert "side only" not in json.dumps(requests[1]) and "answer 1" not in json.dumps(requests[1])


def test_native_side_failure_or_tool_shaped_reply_never_creates_next_request(tmp_path):
    seen = []
    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            number = len(seen)
            if number == 1:
                self.send_response(503)
                data = b'{"error":{"message":"synthetic failure"}}'
            else:
                self.send_response(200)
                message = {"role":"assistant","content":"main answer"}
                finish = "stop"
                if number == 2:
                    message = {"role":"assistant","content":None,"tool_calls":[{"id":"fixture","type":"function",
                        "function":{"name":"not_a_registered_tool","arguments":"{}"}}]}
                    finish = "tool_calls"
                data = json.dumps({"id":f"fixture-{number}","model":body["model"],
                     "choices":[{"index":0,"message":message,"finish_reason":finish}],
                     "usage":{"prompt_tokens":20,"completion_tokens":3,"total_tokens":23}}).encode()
            self.send_header("Content-Type","application/json")
            self.send_header("Content-Length",str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        def log_message(self,*args):
            pass
    server = ThreadingHTTPServer(("127.0.0.1",0),Handler)
    worker = threading.Thread(target=server.serve_forever,daemon=True)
    worker.start()
    try:
        root = tmp_path / "runtime"
        _seed(root, f"http://127.0.0.1:{server.server_port}/v1")
        result = _run(app(), root, '/btw refused side\n/btw unsupported side\nmain survives\n/quit\n')
        assert [event["event"] for event in result] == ["ready","side_failed","side_failed","reply","closed"], result
        assert result[3]["checkpoint"] == 1 and result[3]["text"] == "main answer"
        assert len(seen) == 3, seen
        assert all(not item.get("tools") for item in seen)
        assert "refused side" not in json.dumps(seen[-1]) and "unsupported side" not in json.dumps(seen[-1])
    finally:
        server.shutdown()
        server.server_close()
        worker.join(3)


def test_native_warm_side_only_keeps_exact_durable_checkpoint_bytes(tmp_path, provider):
    import hashlib

    url, requests = provider
    root = tmp_path / "runtime"
    _seed(root,url)
    baseline = _run(app(),root,"ordinary baseline\n/quit\n")
    assert baseline[1]["checkpoint"] == 1

    def durable():
        core = root / "data" / "core"
        return {path.name: hashlib.sha256(path.read_bytes()).digest()
                for path in core.glob("resident_state.v2.*") if path.is_file()}

    before = durable()
    assert before
    side = _run(app(),root,"/btw temporary warm side\n/quit\n")
    assert side[0]["restored"] and side[0]["checkpoint"] == 1
    assert side[1]["event"] == "side_reply"
    assert durable() == before
    resumed = _run(app(),root,"ordinary resumed\n/quit\n")
    assert resumed[0]["checkpoint"] == 1 and resumed[1]["checkpoint"] == 2
    assert len(requests) == 3
    assert "temporary warm side" not in json.dumps(requests[-1])
    assert "answer 2" not in json.dumps(requests[-1])
