"""Process capability used by installed plugin Manager attachments.

The native owner polls its private libuv loop without blocking. Existing
synchronous lifecycle workers may join an exit via the loop descriptor.
"""
from __future__ import annotations

from collections.abc import Awaitable, Callable
from functools import lru_cache
from importlib.util import module_from_spec, spec_from_file_location
import asyncio
import os
from pathlib import Path
import selectors
import signal
import subprocess
import sys
import time
from typing import Protocol

from pal.foundation.native_contracts import bind_native_factory


_Launch = tuple[str, tuple[str, ...], tuple[str, ...]] | tuple[str, tuple[str, ...], tuple[str, ...], int]


class _Owner(Protocol):
    def start(self, launch: _Launch) -> int: ...
    def observe(self) -> tuple[int, int, int | None]: ...
    def confirm(self, pid: int) -> int: ...
    def stop(self, signum: int) -> int: ...


@lru_cache(maxsize=1)
def _factory(image: Path) -> Callable[[int], _Owner]:
    if not image.is_absolute() or image.is_symlink() or image.parent.is_symlink() or not image.is_file():
        raise ImportError("Missing installed Manager process image")
    spec = spec_from_file_location("_pal_plugin_manager", image)
    if spec is None or spec.loader is None:
        raise ImportError("Cannot load Manager process image")
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return bind_native_factory(lambda: ((module.PLUGIN_MANAGER_VERSION,), module.PluginManager),
                               (1,), "incompatible Manager process owner")


def _check(code: int, operation: str) -> None:
    if code < 0:
        raise OSError(-code, f"Manager {operation} failed (libuv {code})")


class ManagerProcess:
    def __init__(self, owner: _Owner, argv: list[str], env: dict[str, str], private_fd: int | None = None,
                 *, descriptor_option: str | None = None):
        self._owner = owner
        self._image = argv[0]
        self.returncode: int | None = None
        arguments = tuple(argv[1:])
        environment = tuple(f"{k}={v}" for k, v in env.items())
        if private_fd is None:
            self.pid = owner.start((argv[0], arguments, environment))
        else:
            arguments = ((*arguments, descriptor_option, "3") if descriptor_option else ("3", *arguments))
            self.pid = owner.start((argv[0], arguments, environment, private_fd))
        _check(self.pid, "spawn")

    def _observe(self) -> int:
        code, fd, self.returncode = self._owner.observe()
        _check(code, "exit observation")
        return fd

    def poll(self) -> int | None:
        self._observe()
        return self.returncode

    def confirm(self, pid: int) -> None:
        _check(self._owner.confirm(pid), "attachment confirmation")

    def terminate(self) -> None:
        _check(self._owner.stop(signal.SIGTERM), "termination")

    def kill(self) -> None:
        _check(self._owner.stop(signal.SIGKILL), "forced termination")

    async def wait_exit(self) -> int:
        """Keep the spawn owner alive. libuv notifies us even while the plugin is idle."""
        loop = asyncio.get_running_loop()
        fd = self._observe()
        if self.returncode is not None:
            return self.returncode
        done: asyncio.Future[int] = loop.create_future()

        def observe() -> None:
            if done.done():
                return
            try:
                code = self.poll()
            except OSError as error:
                done.set_exception(error)
                return
            if code is not None:
                done.set_result(code)

        loop.add_reader(fd, observe)
        try:
            return await done
        finally:
            loop.remove_reader(fd)

    def wait(self, timeout: float) -> int:
        deadline = time.monotonic() + timeout
        fd = self._observe()
        if self.returncode is None:
            with selectors.DefaultSelector() as selector:
                selector.register(fd, selectors.EVENT_READ)
                while self.returncode is None:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        raise subprocess.TimeoutExpired(self._image, timeout)
                    selector.select(remaining)
                    self._observe()
        return self.returncode


def _runtime_image():
    if "PAL_PLUGIN_STATE" in os.environ and "_pal_sidecar" in sys.modules:
        return sys.modules["_pal_sidecar"].__file__
    return vars(sys).get("_pal_language_image")


def launch_manager(argv: list[str], *, env: dict[str, str], start_new_session: bool,
                   endpoint: tuple[str, int] | None = None) -> ManagerProcess | subprocess.Popen[bytes]:
    language = _runtime_image()
    if endpoint is not None:
        option, fd = endpoint
        if type(fd) is not int or fd < 3 or not option.startswith("--") or not start_new_session:
            raise ValueError("invalid Manager endpoint")
        if language is None:
            return subprocess.Popen([*argv, option, str(fd)], env=env, pass_fds=(fd,), start_new_session=True)
        factory = _factory(Path(language).with_name("_pal_plugin_manager.so"))
        return ManagerProcess(factory(1), argv, env, fd, descriptor_option=option)
    if language is None or os.name == "nt":
        return subprocess.Popen(argv, env=env, start_new_session=start_new_session)
    if not start_new_session:
        raise ValueError("Manager requires a private process group")
    factory = _factory(Path(language).with_name("_pal_plugin_manager.so"))
    return ManagerProcess(factory(1), argv, env)


def manager_exit(process: ManagerProcess | subprocess.Popen[bytes] | None) -> Callable[[], Awaitable[int]] | None:
    return process.wait_exit if isinstance(process, ManagerProcess) else None


def confirm_manager(process: ManagerProcess | subprocess.Popen[bytes], pid: int) -> None:
    if isinstance(process, ManagerProcess):
        process.confirm(pid)

def launch_private_manager(argv: list[str], private_fd: int) -> ManagerProcess | subprocess.Popen[bytes]:
    """Give the child one connected RPC stream as its first argument."""
    if type(private_fd) is not int or private_fd < 3:
        raise ValueError("private Manager stream unavailable")
    language = _runtime_image()
    if language is None:
        return subprocess.Popen([argv[0], str(private_fd), *argv[1:]], stdin=subprocess.DEVNULL,
                                stdout=subprocess.DEVNULL, pass_fds=(private_fd,), start_new_session=True)
    factory = _factory(Path(language).with_name("_pal_plugin_manager.so"))
    return ManagerProcess(factory(1), argv, dict(os.environ), private_fd)
