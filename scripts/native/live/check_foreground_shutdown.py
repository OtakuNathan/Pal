"""Interrupt a private resident before headers or after a client-visible SSE delta."""
import asyncio
from contextlib import contextmanager, suppress
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import tempfile
from threading import Event, Thread
from uuid import uuid4

from benchmark_runtime import provision, resident_command
from pal.channel.endpoints.socket_protocol import read_socket_message
from pal.memory.persistence.journal import ResidentJournalStore
from pal.socket_client import default_socket_path
from pal.tty.session import SocketSession


@contextmanager
def held_response(send_delta: bool, drop: bool):
    entered, release = Event(), Event()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            entered.set()
            if not send_delta and (not release.wait(30) or drop):
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            chunk = {"id": "loopback", "model": "loopback", "choices": [
                {"index": 0, "delta": {"role": "assistant", "content": "partial"}, "finish_reason": None}]}
            self.wfile.write(("data: " + json.dumps(chunk) + "\n\n").encode())
            self.wfile.flush()
            if release.wait(30):
                terminal = {"id": "loopback", "model": "loopback", "choices": [
                    {"index": 0, "delta": {}, "finish_reason": "stop"}]}
                with suppress(BrokenPipeError, ConnectionResetError):
                    self.wfile.write(("data: " + json.dumps(terminal) + "\n\ndata: [DONE]\n\n").encode())

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = Thread(target=server.serve_forever)
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}/v1", entered, release
        finally:
            release.set()
            server.shutdown()
            thread.join()


async def check(root: Path, *, native: bool, send_delta: bool, drop: bool = False) -> None:
    with held_response(send_delta, drop) as (url, entered, release):
        provision(root, url)
        with (root / "shutdown.log").open("w") as output:
            child = await asyncio.create_subprocess_exec(
                *resident_command(root, "native" if native else "python"),
                stdout=output, stderr=output, env={**os.environ, "PAL_BENCHMARK_LOCAL_KEY": "local-only",
                                                  "NO_PROXY": "127.0.0.1,localhost", "no_proxy": "127.0.0.1,localhost"})
            session = None
            try:
                async with asyncio.timeout(45):
                    socket = default_socket_path(root)
                    while not socket.is_socket():
                        if child.returncode is not None:
                            raise AssertionError(f"resident exited on startup: {root}")
                        await asyncio.sleep(0.05)
                    reader, writer = await asyncio.open_unix_connection(str(socket))
                    session = SocketSession(reader, writer, read_socket_message, uuid4)
                    request_id = await session.send("interrupt this generation")
                    if send_delta:
                        async for event in session.stream_response(request_id):
                            if event.get("type") == "text_delta" and "partial" in event.get("text", ""):
                                break
                        else:
                            raise AssertionError(f"stream ended before preview: {root}")
                    elif not await asyncio.to_thread(entered.wait, 25):
                        raise AssertionError(f"provider did not receive the request: {root}")
                    child.terminate()
                    if native:
                        # SIGTERM drains a submitted model round. Hold the
                        # terminal until the shutdown request is in flight.
                        await asyncio.sleep(0.2)
                        assert child.returncode is None, "shutdown abandoned a submitted model request"
                        release.set()
                    else:
                        # Portable SDK reads may outlive the closed ingress. Let
                        # the peer close after shutdown has withdrawn the socket.
                        while socket.is_socket() and child.returncode is None:
                            await asyncio.sleep(0.05)
                        release.set()
                    status = await child.wait()
                if status != (1 if drop else 0):
                    raise AssertionError(f"unexpected shutdown status {status}: {root}")
            finally:
                if child.returncode is None:
                    child.kill()
                    await child.wait()
                if session is not None:
                    await session.aclose()
    if drop:
        events = [json.loads(line) for line in (root / "shutdown.log").read_text().splitlines() if line.startswith("{")]
        failure = events[-1]
        assert failure["stage"] == "common_resident_close" and failure["drain_clean"] is False, failure
        assert any(item["extent"] == "uncertain" for item in failure["unresolved_effects"]), failure
    store = ResidentJournalStore(root, read_only=True)
    try:
        turn, = store.read()["modules"]["memory"]["payload"]["l1_turns"]
        roles = [m["role"] for m in turn["messages"]]
        assert (turn["state"], roles) == ("interrupted", ["user"]), (root, turn["state"], roles)
    finally:
        store.close()


async def main() -> None:
    root = Path(tempfile.mkdtemp(prefix="p.stop."))
    for name, native, send_delta in (("python", False, True), ("native", True, True), ("before-head", True, False)):
        await check(root / name, native=native, send_delta=send_delta)
        print(f"{name} interrupted: {root / name}", flush=True)
    await check(root / "lost-response", native=True, send_delta=False, drop=True)
    print("Uncertain submission retained on lost response", flush=True)


if __name__ == "__main__":
    asyncio.run(main())
