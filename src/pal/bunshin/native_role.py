"""Drive one Bunshin role as a `pal-native` child process.

The role is the ordinary common resident: the same C++ Turn, Tool and Memory
owners as the Pal resident, started on a private runtime root and reached over
its configured channel socket. This module is the Manager side of that
channel. It submits the invocation as the first user message and hands the
resident's frames back as role events. It holds no turn, tool or model logic
and imports no native extension.
"""
from __future__ import annotations

from dataclasses import dataclass
import json
import os
from pathlib import Path
import select
import signal
import socket
import subprocess
import time
from typing import Any, cast

from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync


# A turn is over when the resident says so; anything else is a frame to pass on.
TERMINAL_FRAMES = frozenset({"llm_done", "done", "error"})


@dataclass(frozen=True)
class NativeRoleCommand:
    """One launch line of the resident that runs a role."""

    argv: tuple[str, ...]
    socket_path: Path


def role_command(binary: Path, runtime_root: Path, *, python: Path, language_paths: tuple[Path, ...], socket_path: Path) -> NativeRoleCommand:
    """The launch line of the common resident, on a role's private root.

    The role root carries its own endpoint configuration, its channel
    endpoint bound to ``socket_path`` and, when it has Python tool providers,
    ``config/native_tool_providers.json``.
    """
    argv = [str(binary), "dialogue-configured-socket", "--runtime-root", str(runtime_root), "--installed-language-python", str(python)]
    for path in language_paths:
        argv.extend(("--installed-language-path", str(path)))
    argv.append("--enable-tools")
    return NativeRoleCommand(argv=tuple(argv), socket_path=socket_path)


class NativeRoleProcess:
    """One running role: start, submit one invocation, read frames, stop."""

    def __init__(self, command: NativeRoleCommand, *, environment: dict[str, str] | None = None) -> None:
        self._command = command
        self._environment = environment
        self._process: subprocess.Popen[str] | None = None

    def start(self, *, timeout_seconds: float = 30.0) -> dict[str, Any]:
        """Start the resident and return its ready event."""
        process = subprocess.Popen(
            self._command.argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            env=self._environment if self._environment is not None else os.environ.copy(),
        )
        self._process = process
        assert process.stdout is not None
        deadline = time.monotonic() + timeout_seconds
        while True:
            remaining = deadline - time.monotonic()
            ready, _, _ = select.select([process.stdout], [], [], max(0.0, remaining))
            if not ready:
                self._abort("the role resident did not report ready")
            line = process.stdout.readline()
            if not line:
                self._abort(f"the role resident exited before ready (rc={process.poll()})")
            event = cast(dict[str, Any], json.loads(line))
            if event.get("event") == "ready":
                return event
            if event.get("event") == "error":
                self._abort(f"the role resident refused to start: {event}")

    def submit(self, text: str, *, request_id: str, timeout_seconds: float = 120.0) -> list[dict[str, Any]]:
        """Submit one invocation and return every frame up to the terminal one."""
        frames: list[dict[str, Any]] = []
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
            connection.settimeout(timeout_seconds)
            connection.connect(str(self._command.socket_path))
            with connection.makefile("rb") as stream:
                connection.sendall(pack_sidecar_message({
                    "type": "user_message", "request_id": request_id, "text": text, "attachments": [],
                }))
                while True:
                    frame = read_sidecar_message_sync(stream)
                    frames.append(frame)
                    if frame.get("type") in TERMINAL_FRAMES:
                        return frames

    def close(self, *, timeout_seconds: float = 30.0) -> tuple[int, str]:
        """Stop the resident the way an operator does and return its exit status with stderr."""
        process = self._process
        if process is None:
            return 0, ""
        self._process = None
        if process.poll() is None:
            process.send_signal(signal.SIGINT)
        try:
            _stdout, stderr = process.communicate(timeout=timeout_seconds)
        except subprocess.TimeoutExpired:
            process.kill()
            _stdout, stderr = process.communicate()
            raise RuntimeError("the role resident did not stop on SIGINT") from None
        return process.returncode, stderr

    def _abort(self, message: str) -> None:
        process = self._process
        self._process = None
        detail = ""
        if process is not None:
            if process.poll() is None:
                process.kill()
            _stdout, stderr = process.communicate()
            detail = stderr.strip()
        raise RuntimeError(f"{message}{': ' + detail if detail else ''}")

