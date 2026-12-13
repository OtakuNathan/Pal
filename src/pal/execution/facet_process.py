"""Async presentation adapter for the built-in local process capability."""
from __future__ import annotations

import asyncio
from collections.abc import Callable
import errno
import os
import sys
from typing import Protocol, TypeAlias

from pal.execution.contracts import CapabilityResult
from pal.execution.facet_logical import execution_image
from pal.execution.shell_exec import ShellExecTool, _ShellExecution
from pal.foundation.native_contracts import bind_native_factory

_Stream: TypeAlias = tuple[bytes, str, int]
_Receipt: TypeAlias = tuple[int, bool, int | None, bool, bool, bool, _Stream, _Stream]


class LocalProcess(Protocol):
    def start(self, request: tuple[tuple[str, ...], str, int, bytes | None], /) -> int: ...
    def poll(self, cancel: int, /) -> tuple[int, int, _Receipt | None]: ...


ProcessFactory: TypeAlias = Callable[[str], LocalProcess]


def installed_process() -> ProcessFactory:
    module = execution_image("process")
    return bind_native_factory(lambda: ((module.EXECUTION_PROCESS_VERSION,), module.LocalProcess),
                               (1,), "Incompatible execution process image")


async def _receive(owner: LocalProcess) -> _Receipt:
    loop = asyncio.get_running_loop()
    wake = asyncio.Event()
    failure: asyncio.CancelledError | Exception | None = None
    while True:
        descriptor, delay, result = owner.poll(int(failure is not None))
        if result is not None:
            if failure is not None:
                raise failure
            return result
        try:
            if descriptor < 0 or sys.platform != "linux" or failure is not None:
                await asyncio.sleep(.001 if failure is not None or delay < 0 else delay / 1000)
                continue
            wake.clear()
            loop.add_reader(descriptor, wake.set)
            timer = None
            try:
                if delay >= 0:
                    timer = loop.call_later(delay / 1000, wake.set)
                await wake.wait()
            finally:
                if timer is not None:
                    timer.cancel()
                loop.remove_reader(descriptor)
        except (asyncio.CancelledError, Exception) as exc:
            # Stop through the same owner, then drain the physical receipt.
            if failure is None:
                failure = exc


async def run_local(factory: ProcessFactory, args: dict[str, object]) -> CapabilityResult:
    tool = ShellExecTool()
    prepared = tool.prepare_request(args)
    if isinstance(prepared, CapabilityResult):
        return prepared
    cmd, cwd, timeout, request = prepared
    owner = factory(str(request.output_root))
    error = owner.start((tuple(request.argv), cwd or "", timeout, request.stdin_bytes))
    if not error:
        error, request.started, request.returncode, timeout_hit, cancelled, killed, out, err = await _receive(owner)
        if not error:
            diagnostics = [f"{name} could not be read: {os.strerror(stream[2])}"
                           for name, stream in (("stdout", out), ("stderr", err)) if stream[2]]
            execution = _ShellExecution(
                returncode=request.returncode, started=request.started,
                stdout=out[0].decode("utf-8", errors="replace"), stderr=err[0].decode("utf-8", errors="replace"),
                stdout_sha256=out[1], stderr_sha256=err[1], timed_out=timeout_hit, cancelled=cancelled,
                termination_signal="SIGKILL" if killed else "", descendants_terminated=killed,
                output_error="\n".join(diagnostics), output_error_code="output_read_failed" if diagnostics else "",
            )
            return tool._execution_result(cmd, cwd, timeout, execution)
    filename = cwd if cwd and error in (errno.ENOENT, errno.ENOTDIR) else request.argv[0]
    return tool._execution_failure(cmd, cwd, timeout, OSError(error, os.strerror(error), filename), request)
