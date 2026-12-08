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


@pytest.mark.parametrize("mode", ["parallel-side", "human-parallel-side"])
def test_native_parallel_side_slots_overlap_and_keep_original_snapshot(tmp_path, mode):
    import os
    import subprocess

    build = app().parent
    driver = build / "native_dialogue_driver"
    assert driver.is_file()
    seen = {}
    lock = threading.Lock()
    both = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            value = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            name = next(item for message in reversed(value["messages"])
                        for item in ("baseline","parallel main","parallel side","late main","late side")
                        if item + " question" in json.dumps(message))
            with lock:
                assert name not in seen
                seen[name] = value
                if "parallel main" in seen and "parallel side" in seen:
                    both.set()
            if name.startswith("parallel"):
                assert both.wait(10), "main and side requests did not physically overlap"
            assert self.path.endswith("/messages")
            data = json.dumps({"id":"provider-"+name,"model":value["model"],
                "type":"message","role":"assistant","content":[{"type":"text","text":name+" answer"}],
                "stop_reason":"end_turn","stop_sequence":None,
                "usage":{"input_tokens":20,"output_tokens":4}}).encode()
            self.send_response(200)
            self.send_header("Content-Type","application/json")
            self.send_header("Content-Length",str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self,*args):
            pass

    server=ThreadingHTTPServer(("127.0.0.1",0),Handler)
    worker=threading.Thread(target=server.serve_forever,daemon=True)
    worker.start()
    try:
        cmd=[str(driver),str(build/"pal_model_openai_completion.so"),
             f"http://127.0.0.1:{server.server_port}/v1",mode]
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK")=="1":
            cmd=["valgrind","--error-exitcode=99","--leak-check=full",
                 "--errors-for-leak-kinds=definite,indirect,possible","--track-fds=yes",*cmd]
        result=subprocess.run(cmd,capture_output=True,text=True,timeout=90,
              env={**os.environ,"PYTHONPATH":"/not-a-python-runtime"})
        assert result.returncode==0,(result.stdout,result.stderr)
        assert both.is_set() and set(seen)=={"baseline","parallel main","parallel side","late main","late side"}
        as_text={name:json.dumps(value,ensure_ascii=False) for name,value in seen.items()}
        assert "baseline answer" in as_text["parallel side"]
        assert "parallel main question" not in as_text["parallel side"]
        assert "parallel side question" not in as_text["late main"]
        assert "parallel side answer" not in as_text["late main"]
        assert "parallel main answer" in as_text["late side"]
        assert "late main question" not in as_text["late side"] and "late main answer" not in as_text["late side"]
        assert all(not value.get("tools") for value in seen.values())
    finally:
        both.set()
        server.shutdown()
        server.server_close()
        worker.join(3)
