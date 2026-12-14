"""Compare public/raw and private/filtered polls against local SSE heartbeats.

Run with PYTHONPATH=python:.:<native build>. Only loopback HTTP is used.
"""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import select
import statistics
import threading
import time

import _pal_native_resident as module
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR
from pal.llm.native_model_service import NativeActivity, NativeComplete, NativeEndpointConfig, NativeFailure, NativeModelHost


def frames():
    prefix = b": heartbeat\n\n"
    events = [
        {"id": "offline", "model": "offline", "choices": [{"index": 0, "delta": {"content": "answer"}, "finish_reason": None}]},
        {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
    ]
    return [prefix] * 100 + [b"data: " + json.dumps(event).encode() + b"\n\n" for event in events] + [b"data: [DONE]\n\n"]


def measure(host, config, filtered):
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="u"),), (), GenerationPolicyIR(128))
    receipt = host.generate(config.endpoint_id, request, "response", stream=True, timeout_ms=2000, config=config, poll=True)
    assert receipt.poll_fd is not None
    number = receipt.stream_id
    tickets = activities = 0
    start = time.process_time_ns()
    try:
        while True:
            ticket = host.begin_poll(number, presentation=filtered)
            tickets += 1
            value = None
            while value is None:
                assert select.select([receipt.poll_fd], [], [], 5)[0]
                if filtered:
                    value, error = host.take_presentation_poll(number, ticket, "response")
                else:
                    value, error = host.take_poll(number, ticket)
                assert error is None
            if isinstance(value, NativeActivity) and value.http_status is None:
                activities += 1
            if isinstance(value, NativeFailure):
                raise AssertionError(value)
            if isinstance(value, NativeComplete):
                assert value.response.message.text == "answer"
                return tickets, activities, (time.process_time_ns() - start) / 1000
    finally:
        host.close_poll(number)
        host.close_stream(number)


def run():
    assert module.MODEL_FILTERED_PRESENTATION_POLL_ENABLED

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            chunks = frames()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(sum(map(len, chunks))))
            self.end_headers()
            try:
                for chunk in chunks:
                    self.wfile.write(chunk)
                    self.wfile.flush()
                    if chunk.startswith(b":"):
                        time.sleep(.008)
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(module)
    config = NativeEndpointConfig("benchmark", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                  "openai_completion", "offline", ())
    try:
        samples = {False: [], True: []}
        for turn in range(7):
            for filtered in ((False, True) if turn % 2 == 0 else (True, False)):
                samples[filtered].append(measure(host, config, filtered))
        for filtered, rows in samples.items():
            print("filtered" if filtered else "raw", rows, "median", tuple(statistics.median(row[i] for row in rows) for i in range(3)), flush=True)
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


if __name__ == "__main__":
    run()
