"""Exercise fd 3, fd 4, stream revocation and datagrams on an isolated fixture.

Without --image this uses local pipes and never invokes Docker. With --image
use a local, digest-pinned Linux SDK image on a Mac with Docker Desktop.
"""
from __future__ import annotations

import argparse
import asyncio
import os
from pathlib import Path
import socket
import sys
import tempfile

from pal.plugins import docker_relay


_PROBE = r"""
import os
from pathlib import Path
import socket
import sys

if sys.argv[1] == "container":
    assert os.getuid() != 0
    assert not Path("/var/run/docker.sock").exists()
    assert os.statvfs("/pal/plugin").f_flag & os.ST_RDONLY
    assert os.statvfs("/").f_flag & os.ST_RDONLY
    assert set(name for _, name in socket.if_nameindex()) <= {"lo"}
    assert os.environ["PAL_PLUGIN_STATE"] == "/pal/state"
    Path("/pal/state/receipt").write_text("ok")

control = socket.socket(fileno=3)
rights = socket.socket(fileno=4)
rights.setblocking(False)

def grant():
    marker, fds, flags, _ = socket.recv_fds(rights, 32, 1)
    assert marker == b"71" and len(fds) == 1
    return socket.socket(fileno=fds[0])

assert control.recv(1) == b"?"
stream, events = grant(), grant()
events.send(b"test")
events.send(b"two")
while chunk := stream.recv(65536):
    stream.sendall(chunk)
stream.close()
events.close()
control.sendall(b"!")
control.close()
"""


async def exercise(image=None):
    loop = asyncio.get_running_loop()
    with tempfile.TemporaryDirectory(prefix="pal-relay-") as root:
        state = Path(root).resolve() / "state"
        code = state.with_name("plugin")
        code.mkdir()
        state.mkdir(mode=0o700)
        plugin = code / "probe.py"
        plugin.write_text(_PROBE)
        client, broker = socket.socketpair()
        out, rights = socket.socketpair(type=socket.SOCK_DGRAM)
        peer, peer_grant = socket.socketpair()
        events, event_grant = socket.socketpair(type=socket.SOCK_DGRAM)
        if image is None:
            command = [sys.executable, "-I", "-B", docker_relay.__file__, "inside",
                       sys.executable, "-I", "-B", str(plugin), "protocol"]
            run = docker_relay._outside(broker, rights, command)
        else:
            if sys.platform != "darwin":
                raise RuntimeError("Docker Desktop acceptance runs on macOS only")
            run = docker_relay._host(broker, rights, {
                "image": image, "network": False,
                "mounts": [(str(state), "/pal/state", True), (str(code), "/pal/plugin", False)],
                "command": ["/opt/pal/bin/python", "-I", "-B", "/pal/plugin/probe.py", "container"],
            })
        with broker, rights, client, out, peer, events, peer_grant, event_grant:
            for port in (client, peer, events):
                port.setblocking(False)
            async with asyncio.timeout(25), asyncio.TaskGroup() as group:
                connection = group.create_task(run)
                for port in (peer_grant, event_grant):
                    assert socket.send_fds(out, [b"71"], [port.fileno()]) == 2
                    port.close()
                await loop.sock_sendall(client, b"?")
                assert await loop.sock_recv(events, 128) == b"test"
                assert await loop.sock_recv(events, 128) == b"two"
                payload = bytes(range(256)) * 8301
                send = group.create_task(loop.sock_sendall(peer, payload))
                received = bytearray()
                while len(received) < len(payload):
                    chunk = await loop.sock_recv(peer, 65536)
                    assert chunk
                    received.extend(chunk)
                await send
                assert payload == received
                peer.close()
                assert await loop.sock_recv(client, 16) == b"!"
                assert await connection == 0
                if image:
                    assert (state / "receipt").read_text() == "ok"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", help="pinned Docker image, local only")
    options = parser.parse_args()
    asyncio.run(exercise(options.image))
    print("Docker Desktop isolation passed" if options.image else "Local relay protocol passed (no Docker)")
