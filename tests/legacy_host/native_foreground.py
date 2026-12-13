"""Process entry for a foreground FF resident and its Python effect owner."""
from __future__ import annotations

import asyncio
import json
from concurrent.futures import Future
from contextlib import ExitStack
from contextvars import ContextVar
from dataclasses import dataclass
from signal import SIGINT, SIGTERM, set_wakeup_fd, signal
import signal as signals
import socket
import sys
from threading import Thread
from types import ModuleType
from typing import Any, Callable, Coroutine

from pal.core.native_backend import NativeDrainError


@dataclass
class ForegroundHost:
    placement: object
    incoming: socket.socket
    session: Any = None

    def open(self, module: ModuleType, users: int, events: int) -> Any:
        if self.session is not None:
            raise RuntimeError("foreground resident is already bound")
        self.session = module.LiveSession(users, events, True, self.placement)
        return self.session

    def finish(self) -> None:
        session, self.session = self.session, None
        if session is None:
            return
        session.abandon_owner()
        report = json.loads(session.join_json())
        if not report["clean"]:
            diagnostic = f"foreground resident retained unresolved work: {report}"
            error = sys.exception()
            if error is None:
                raise NativeDrainError(diagnostic)
            if not isinstance(error, NativeDrainError):
                error.add_note(diagnostic)

    def receive_signals(self, stop: Callable[[], None], debug: Callable[[], None]) -> None:
        try:
            received = self.incoming.recv(4096)
        except BlockingIOError:
            return
        for signum in received:
            if signum in (SIGINT, SIGTERM):
                stop()
            elif signum == signals.SIGUSR1:
                debug()


current_foreground: ContextVar[ForegroundHost | None] = ContextVar("pal_foreground", default=None)


def run_foreground(module: ModuleType, start: Callable[[], Coroutine[Any, Any, int]]) -> int:
    result: Future[int] = Future()
    placement = module.make_foreground()
    with ExitStack() as resources:
        incoming, outgoing = socket.socketpair()
        resources.enter_context(incoming)
        resources.enter_context(outgoing)
        incoming.setblocking(False)
        outgoing.setblocking(False)
        old_fd = set_wakeup_fd(outgoing.fileno())
        resources.callback(set_wakeup_fd, old_fd)
        for signum in (SIGINT, SIGTERM, signals.SIGUSR1):
            previous = signal(signum, lambda *_: None)
            resources.callback(signal, signum, previous)
        host = ForegroundHost(placement, incoming)

        def effects() -> None:
            token = current_foreground.set(host)
            try:
                try:
                    status = asyncio.run(start())
                finally:
                    host.finish()
            except BaseException as error:
                result.set_exception(error)
            else:
                result.set_result(status)
            finally:
                module.withdraw_foreground(placement)
                current_foreground.reset(token)

        worker = Thread(target=effects, name="pal-python-effects")
        worker.start()
        try:
            module.drive_foreground(placement)
        finally:
            worker.join()
    return result.result()
