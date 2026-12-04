"""Real WS transport capability under the resident's model-lane socket owner."""
from pathlib import Path
import os
import subprocess
import threading

import pytest
from websockets.sync.server import serve
from websockets.exceptions import ConnectionClosed


def test_socket_owner_echo_capacity_and_physical_join():
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_model_socket_owner_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native model socket owner driver not built")
    seen = []

    def handler(socket):
        seen.append(socket.request.headers["X-Arbitrary"])
        try:
            assert socket.recv(timeout=3) == "hello"
            socket.send("world")
            socket.recv(timeout=3)
        except ConnectionClosed:
            pass

    with serve(handler, "127.0.0.1", 0, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            url = f"ws://127.0.0.1:{server.socket.getsockname()[1]}/test"
            result = subprocess.run([str(driver), "loopback", url], capture_output=True, text=True, timeout=8)
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert result.stdout.strip() == "passed"
            assert seen == ["one"]
        finally:
            server.shutdown()
            thread.join(2)
