"""Docker Desktop transport for a single sandboxed attachment.

This file runs outside Resident and also as the container entry point. It uses
only the standard library. Portal bytes remain opaque. Only the host can grant
new streams. The process in the container never receives Docker credentials.
"""
from __future__ import annotations

import asyncio
from dataclasses import dataclass
import fcntl
import os
from pathlib import Path
import re
import signal
import socket
import struct
import subprocess
import sys
import tempfile


_HEADER = struct.Struct("!4sBII")
_MAGIC = b"PSB1"
_DATA, _END, _STREAM, _DATAGRAM = range(4)
_LIMIT = 256 * 1024
_MAX_PORTS = 128
_PYTHON = "/opt/pal/bin/python"
_RELAY = "/opt/pal/relay.py"
_STATE = {
    "/pal/state": "PAL_PLUGIN_STATE",
    "/pal/inbox": "PAL_BACKGROUND_INBOX",
    "/pal/models": "PAL_TASK_MODELS",
    "/pal/memory": "PAL_MEMORY_STORE",
    "/pal/archive": "PAL_SCHEDULED_ARCHIVE",
}


def docker_arguments(image: str, mounts: list[tuple[str, str, bool]], command: list[str],
                     *, network: bool, cid_file: str) -> list[str]:
    """Build an argv for a host-admitted digest and explicit bind grants."""
    if not re.fullmatch(r"(?:[a-z0-9][a-z0-9./_:-]*@)?sha256:[0-9a-f]{64}", image):
        raise ValueError("Docker requires a pinned local image")
    if not command or command[0] not in (_PYTHON, "/pal/plugin/sidecar"):
        raise ValueError("Unsupported guest entry")
    options = [
        "run", "--rm", "--init", "--interactive", "--pull=never", "--read-only",
        "--cap-drop=ALL", "--security-opt=no-new-privileges", "--pids-limit=256",
        "--network=bridge" if network else "--network=none",
        "--user", f"{os.getuid()}:{os.getgid()}", "--cidfile", cid_file,
        "--tmpfs", "/tmp:rw,nosuid,nodev,mode=1777", "--workdir", "/pal/state",
        "--env", "HOME=/tmp", "--env", "LC_ALL=C.UTF-8",
    ]
    seen = set()
    for source, target, writable in mounts + [(str(Path(__file__).resolve()), _RELAY, False)]:
        if (not os.path.isabs(source) or os.path.realpath(source, strict=True) != source
                or any(c in source for c in ',"\n\r\0') or target in seen
                or target not in {*_STATE, "/pal/plugin", _RELAY}
                or writable != (target in {"/pal/state", "/pal/inbox", "/pal/memory"})):
            raise ValueError("Invalid Docker bind grant")
        seen.add(target)
        options.extend(["--mount", f"type=bind,src={source},dst={target}" + ("" if writable else ",readonly")])
        if target in _STATE:
            options.extend(["--env", f"{_STATE[target]}={target}"])
    if not {"/pal/plugin", "/pal/state"} <= seen:
        raise ValueError("Missing required Docker mounts")
    return [*options, "--entrypoint", _PYTHON, image, "-I", "-B", _RELAY, "inside", *command]


@dataclass
class _Port:
    sock: socket.socket
    task: asyncio.Task | None = None


class Relay:
    """A bounded stream per capability plus fd 3 for the Portal control RPC."""

    def __init__(self, control, transfers, *, host):
        self.host = host
        self.transfers = transfers
        self.ports = {0: _Port(control)}
        self.serial = 0

    async def run(self, reader, writer):
        self.writer = writer
        self.transfers.setblocking(False)
        self.finished = asyncio.Event()
        try:
            async with asyncio.TaskGroup() as group:
                self.group = group
                self.attach(0)
                down = group.create_task(self.receive(reader))
                await self.finished.wait()
                down.cancel()
                for port in self.ports.values():
                    if port.task:
                        port.task.cancel()
        finally:
            for port in self.ports.values():
                port.sock.close()
            self.ports.clear()
            self.transfers.close()
            writer.close()

    def attach(self, serial):
        port = self.ports[serial]
        port.sock.setblocking(False)
        port.task = self.group.create_task(self.forward(serial, port.sock))

    def write(self, op, serial, data=b""):
        self.writer.write(_HEADER.pack(_MAGIC, op, serial, len(data)) + data)

    def issue(self):
        # Session transfers fd 4 before the corresponding control write.
        # Drain rights after reading fd 3 and issue them ahead of those bytes.
        while True:
            try:
                marker, fds, flags, _ = socket.recv_fds(self.transfers, 32, 1)
            except BlockingIOError:
                return
            if (len(fds) != 1 or flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC)
                    or not marker.isdigit() or len(self.ports) >= _MAX_PORTS):
                for fd in fds:
                    os.close(fd)
                raise ValueError("Invalid descriptor transfer")
            sock = socket.socket(fileno=fds[0])
            sock.set_inheritable(False)
            if sock.family != socket.AF_UNIX or sock.type not in (socket.SOCK_STREAM, socket.SOCK_DGRAM):
                sock.close()
                raise ValueError("Expected a local stream or datagram")
            self.serial += 1
            self.write(_STREAM if sock.type == socket.SOCK_STREAM else _DATAGRAM, self.serial, marker)
            self.ports[self.serial] = _Port(sock)
            self.attach(self.serial)

    def grant(self, serial, op, label):
        if (self.host or serial != self.serial + 1 or len(self.ports) >= _MAX_PORTS
                or not label.isdigit() or len(label) > 32):
            raise ValueError("Unannounced capability")
        self.serial = serial
        local, remote = socket.socketpair(type=socket.SOCK_STREAM if op == _STREAM else socket.SOCK_DGRAM)
        try:
            with remote:
                if socket.send_fds(self.transfers, [label], [remote.fileno()]) != len(label):
                    raise ConnectionError("Incomplete grant")
            self.ports[serial] = _Port(local)
            self.attach(serial)
        except BaseException:
            local.close()
            raise

    async def forward(self, serial, sock):
        try:
            while True:
                try:
                    data = await asyncio.get_running_loop().sock_recv(sock, _LIMIT + 1 if sock.type == socket.SOCK_DGRAM else 65536)
                except ConnectionError:
                    break
                if not data and sock.type == socket.SOCK_STREAM:
                    break
                if len(data) > _LIMIT:
                    raise ValueError("Oversized datagram")
                if self.host and serial == 0:
                    self.issue()
                self.write(_DATA, serial, data)
                await self.writer.drain()
        except ConnectionError:
            self.finished.set()
            return
        if self.ports.pop(serial, None):
            sock.close()
            self.write(_END, serial)
            await self.writer.drain()
        if not serial:
            self.finished.set()

    async def receive(self, reader):
        try:
            while True:
                magic, op, serial, size = _HEADER.unpack(await reader.readexactly(_HEADER.size))
                if magic != _MAGIC or size > _LIMIT or op > _DATAGRAM or (op == _END and size):
                    raise ValueError("Invalid relay frame")
                body = await reader.readexactly(size)
                if op in (_STREAM, _DATAGRAM):
                    self.grant(serial, op, body)
                    continue
                if serial > self.serial:
                    raise ValueError("Unknown stream")
                port = self.ports.get(serial)
                if port is None:
                    # Revocation can cross a last in-flight write.
                    continue
                if op == _DATA:
                    try:
                        if port.sock.type == socket.SOCK_DGRAM:
                            if port.sock.send(body) != size:
                                raise ConnectionError("Incomplete datagram")
                        else:
                            await asyncio.get_running_loop().sock_sendall(port.sock, body)
                    except ConnectionError:
                        self.write(_END, serial)
                    else:
                        continue
                port.task.cancel()
                port.sock.close()
                del self.ports[serial]
                if not serial:
                    return
        except asyncio.IncompleteReadError as error:
            if error.partial or 0 in self.ports:
                raise ConnectionError("Relay disconnected") from None
        finally:
            self.finished.set()

async def _finish(process, timeout=5):
    try:
        return await asyncio.wait_for(process.wait(), timeout)
    except TimeoutError:
        if process.returncode is None:
            process.kill()
        await process.wait()
        raise RuntimeError("Timed out reaping attachment") from None


async def _inside(command: list[str]) -> int:
    loop = asyncio.get_running_loop()
    reader = asyncio.StreamReader()
    incoming, _ = await loop.connect_read_pipe(lambda: asyncio.StreamReaderProtocol(reader), sys.stdin.buffer)
    protocol = asyncio.streams.FlowControlMixin(loop=loop)
    outgoing, _ = await loop.connect_write_pipe(lambda: protocol, sys.stdout.buffer)
    writer = asyncio.StreamWriter(outgoing, protocol, reader, loop)
    control, child = socket.socketpair()
    rights, peer = socket.socketpair(type=socket.SOCK_DGRAM)
    try:
        with child, peer:
            process = await asyncio.create_subprocess_exec(
                sys.executable, "-I", "-B", __file__, "exec", str(child.fileno()), str(peer.fileno()), *command,
                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, pass_fds=(child.fileno(), peer.fileno()),
            )
        try:
            await Relay(control, rights, host=False).run(reader, writer)
        finally:
            status = await _finish(process)
        return status
    finally:
        incoming.close()
        control.close()
        rights.close()


async def _outside(control, transfers, command: list[str]) -> int:
    process = await asyncio.create_subprocess_exec(
        *command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        env={"PATH": "/usr/bin:/bin", "HOME": "/nonexistent", "LC_ALL": "C"},
    )
    try:
        await Relay(control, transfers, host=True).run(process.stdout, process.stdin)
    finally:
        status = await _finish(process)
    return status


async def _host(control, transfers, plan: dict) -> int:
    cli = ["/Applications/Docker.app/Contents/Resources/bin/docker", "--host=unix:///var/run/docker.sock"]
    loop = asyncio.get_running_loop()
    current = asyncio.current_task()
    loop.add_signal_handler(signal.SIGTERM, current.cancel)
    with tempfile.TemporaryDirectory(prefix="pal-docker-") as directory:
        cid = Path(directory) / "container.id"
        args = docker_arguments(**plan, cid_file=str(cid))
        status = None
        try:
            status = await _outside(control, transfers, [*cli, *args])
            if status == 0:
                return 0
        finally:
            loop.remove_signal_handler(signal.SIGTERM)
            # --rm is authoritative on a normal exit. If the CLI died before
            # exit, address only this attachment's daemon-issued container ID.
            if cid.exists() and status != 0:
                identity = cid.read_text().strip()
                if not re.fullmatch(r"[0-9a-f]{64}", identity):
                    raise RuntimeError("Invalid Docker container ID")
                remove = await asyncio.create_subprocess_exec(
                    *cli, "rm", "--force", identity, stdout=subprocess.DEVNULL,
                    env={"PATH": "/usr/bin:/bin", "HOME": "/nonexistent"},
                )
                if await _finish(remove):
                    print("Docker cleanup could not be confirmed", file=sys.stderr)
        return status


def main(args: list[str]) -> int:
    if args[0] == "inside":
        return asyncio.run(_inside(args[1:]))
    if args[0] == "exec":
        # Duplicate above 4 first, including when both numbers are in use.
        internal = [fcntl.fcntl(int(n), fcntl.F_DUPFD_CLOEXEC, 5) for n in args[1:3]]
        for fd in args[1:3]:
            os.close(int(fd))
        for target, fd in enumerate(internal, 3):
            os.dup2(fd, target)
        os.execv(args[3], args[3:])
    if args[0] == "host" and len(args) == 2:
        import json
        with socket.socket(fileno=3) as control, socket.socket(fileno=4) as transfers:
            return asyncio.run(_host(control, transfers, json.loads(args[1])))
    raise ValueError("Invalid relay invocation")


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
