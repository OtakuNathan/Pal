"""Physical event mailboxes. Native owns the projection and event order."""
from __future__ import annotations

import asyncio
import json
import logging
from collections import deque
from collections.abc import Callable, Iterable
from copy import deepcopy
from pathlib import Path
from threading import Lock
from typing import Any

Event = dict[str, Any]
Handler = Callable[[str, Event], None]
_log = logging.getLogger(__name__)
# Protect only the cross-interpreter-thread handoff. Never hold over user code.
_gate = Lock()
_listeners: dict[str, set[Subscription]] = {}
_states: dict[str, Event] = {}


class Subscription:
    """One coalesced wakeup per bounded mailbox. Close on the subscribing loop."""

    def __init__(self, root: str, handler: Handler, topics: Iterable[str] | None, limit: int, state_handler: Callable[[Event], None] | None,
                 loop: asyncio.AbstractEventLoop | None = None):
        if limit < 2:
            raise ValueError("core event mailbox must hold a snapshot and an event")
        self.root = root
        self.loop = loop or asyncio.get_running_loop()
        self.handler = handler
        self.state_handler = state_handler
        self.topics = None if topics is None else frozenset(topics)
        self.limit = limit
        self.dropped = 0
        self._pending: deque[tuple[str, Event, Event | None]] = deque()
        self._scheduled = False
        self._closed = False

    def _offer(self, topic: str, event: Event, state: Event | None = None) -> None:
        if topic != "runtime.snapshot" and self.topics is not None and topic not in self.topics:
            return
        if len(self._pending) >= self.limit:
            self.dropped += len(self._pending)
            self._pending.clear()
            if topic != "runtime.snapshot" and self.root in _states:
                self._pending.append(("runtime.snapshot", _states[self.root], None))
        self._pending.append((topic, event, state))
        if not self._scheduled:
            self.loop.call_soon_threadsafe(self._drain)
            self._scheduled = True

    def _drain(self) -> None:
        with _gate:
            batch, self._pending = self._pending, deque()
            self._scheduled = False
        for topic, event, state in batch:
            if self._closed:
                return
            if topic == "runtime.snapshot":
                state = event
            if self.state_handler and state is not None:
                try:
                    self.state_handler(deepcopy(state))
                except Exception:
                    _log.exception("runtime state observer failed")
                if self._closed:
                    return
            try:
                self.handler(topic, deepcopy(event))
            except Exception:
                _log.exception("core event observer failed for %s", topic)

    def close(self) -> None:
        with _gate:
            self._closed = True
            self._pending.clear()
            listeners = _listeners.get(self.root)
            if listeners is not None:
                listeners.discard(self)
                if not listeners:
                    del _listeners[self.root]


def subscribe_core_events(runtime_root: Path, handler: Handler, topics: Iterable[str] | None = None,
                          *, max_pending: int = 128,
                          state_handler: Callable[[Event], None] | None = None,
                          loop: asyncio.AbstractEventLoop | None = None) -> Subscription:
    root = str(runtime_root)
    sub = Subscription(root, handler, topics, max_pending, state_handler, loop)
    with _gate:
        if root in _states:
            sub._offer("runtime.snapshot", _states[root])
        _listeners.setdefault(root, set()).add(sub)
    return sub


def post_core_observation(root: str, wire: str) -> int:
    try:
        frame = json.loads(wire)
        topic, event = frame["topic"], frame["event"]
        failed = False
        with _gate:
            if topic == "runtime.snapshot":
                _states[root] = event
            elif "state" in frame:
                _states[root] = frame["state"]
            listeners = _listeners.get(root, set())
            for sub in tuple(listeners):
                try:
                    sub._offer(topic, event, frame.get("state"))
                except Exception:
                    listeners.discard(sub)
                    failed = True
        return int(not failed)
    except Exception as error:
        _log.error("Core observation dispatch failed (%s)", type(error).__name__)
        return 0
