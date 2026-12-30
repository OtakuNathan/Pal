"""Plugin-side Portal endpoint. One process serves one installed attachment."""
from __future__ import annotations

import asyncio
from contextvars import ContextVar
from collections.abc import Awaitable, Callable
from dataclasses import dataclass
import json
import os
import socket
import sys
import re
import struct
from typing import Any

import _pal_sidecar as rpc
from pal.plugins.peers import Peers
from jsonschema import Draft202012Validator, ValidationError
from referencing import Registry


_consent: ContextVar[Callable | None] = ContextVar("private_execution_consent", default=None)


async def request_approval(prompt):
    """Ask at most once, from the handler of this exact invocation only."""
    from pal.execution.native_approval import Decision
    ask = _consent.get()
    return Decision.UNAVAILABLE if ask is None else await ask(prompt)


def _encode(value: Any) -> bytes:
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode()


def _argument_error(error: ValidationError) -> bytes:
    """Report a bounded field path and rule without echoing the failing value."""
    path = list(error.absolute_path)
    rule = error.validator
    if isinstance(error.instance, dict) and rule == "required":
        missing = next((key for key in error.validator_value if key not in error.instance), None)
        if missing is not None:
            path.append(missing)
    elif isinstance(error.instance, dict) and rule == "additionalProperties" and error.validator_value is False:
        fields = error.schema.get("properties", {})
        patterns = error.schema.get("patternProperties", {})
        for name in error.instance:
            if name not in fields and not any(re.search(pattern, name) for pattern in patterns):
                path.append(name)
                break
    elif rule == "type" and isinstance(error.validator_value, str):
        rule = "type " + error.validator_value
    location = "$"
    for part in path[:16]:
        if type(part) is int:
            location += f"[{part}]"
        elif isinstance(part, str) and re.fullmatch(r"[a-zA-Z_][a-zA-Z0-9_]{0,63}", part):
            location += "." + part
        else:
            location += "[*]"
    if len(path) > 16:
        location += "..."
    return _encode({"field": location, "rule": rule or "schema"})


@dataclass(frozen=True)
class Delivery:
    commit: Callable[[], Awaitable[None]]
    abort: Callable[[], Awaitable[None]]
    acknowledge: Callable[[], Awaitable[None]]


@dataclass(frozen=True)
class Result:
    content: str
    effect: str
    delivery: Delivery | None = None
    ok: bool = True
    structured: dict[str, Any] | None = None
    retry: str | None = None
    metadata: dict[str, Any] | None = None
    detail: dict[str, Any] | None = None

    meta: str = ""

    def payload(self) -> dict[str, Any]:
        if self.detail is not None and "transform" in self.detail:
            if set(self.detail) != {"transform"} or self.delivery is not None or self.ok:
                raise ValueError("unexpected side effects during transform")
            return self.detail
        if self.effect not in {"none", "not_started", "not_applied", "applied", "unknown"}:
            raise ValueError("undeclared effect")
        if not self.ok and (self.retry not in {"correct_input", "safe", "reconcile_first", "do_not_retry"}
                            or not (self.content.strip() or self.meta.strip())):
            raise ValueError("failure requires a cause, recovery and retry classification")
        if self.ok and (self.retry is not None or self.effect in {"not_started", "unknown"}):
            raise ValueError("success requires a confirmed effect and cannot request a retry")
        if self.effect == "unknown" and self.retry not in {"reconcile_first", "do_not_retry"}:
            raise ValueError("unknown effects cannot be replayed")
        return {"ok": self.ok, "content": self.content, "meta": self.meta, "effect": self.effect, "retry": self.retry,
                "structured": self.structured, "metadata": self.metadata, "detail": self.detail}


Handler = Callable[[dict[str, Any]], Awaitable[Result]]


class Plugin:
    def __init__(self, name: str):
        if not re.fullmatch(r"[a-zA-Z0-9_][a-zA-Z0-9_.-]{0,127}", name):
            raise ValueError("empty provider")
        self.name = name
        self.peers = Peers(name)
        self._tools: dict[str, tuple[dict, Draft202012Validator, Handler]] = {}

    def tool(self, **declaration: Any) -> Callable[[Handler], Handler]:
        for field in ("alias", "canonical", "description", "use_when", "do_not_use_when"):
            if not isinstance(declaration.get(field), str) or not declaration[field].strip():
                raise ValueError(f"missing tool field {field}")
        alias = declaration["alias"]
        access = declaration.setdefault("lifecycle_access", "shared")
        safe = declaration.get("is_parallel_safe")
        if type(safe) is not bool or access not in ("shared", "owner_managed", "exclusive") or (safe and access != "shared"):
            raise ValueError(f"{alias}: invalid or missing is_parallel_safe")
        if not re.fullmatch(r"[a-zA-Z0-9_]{1,96}", alias):
            raise ValueError("invalid alias")
        declaration = {
            "mode": "indirect", "domain": self.name, "module_id": self.name,
            "namespace": "operation", "family": self.name, "tags": [],
            "summary": declaration["description"], "examples": [], "next_tool_hints": [],
            "requires_approval": False, "consent": "none", "context_purpose": "tool_output",
            "effect": "none", "retry_policy": "never_automatic",
            **declaration,
        }
        schema = declaration["input_schema"]
        if not isinstance(schema, dict) or schema.get("type") != "object":
            raise ValueError("expected object input schema")
        Draft202012Validator.check_schema(schema)
        validator = Draft202012Validator(schema, registry=Registry())

        def register(handler: Handler) -> Handler:
            if alias in self._tools:
                raise ValueError(f"duplicate alias {alias}")
            self._tools[alias] = declaration, validator, handler
            return handler
        return register

    def describe(self) -> bytes:
        return _encode({"protocol": "pal.sidecar.v1", "provider": self.name,
                        "tools": [row[0] for row in self._tools.values()], **self.peers.declare(),
                        **({"tool_result_api": 3} if self._tools else {})})

    async def call(self, data: dict[str, Any], handler: Handler) -> Result:
        return await handler(data["arguments"])

    def delegate_original(self, alias: str, arguments: dict[str, Any]) -> bool:
        """Request a single use of the unchanged invocation from a granted base provider."""
        return False

    def resolve(self, data: dict):
        return self._tools.get(data["alias"])

    def authorize(self, data: dict) -> bool:
        # A declared plugin policy requires an explicit positive decision.
        return False

    def idle(self) -> bool:
        return True

    async def probe_idle(self) -> bool:
        return self.idle()

    async def operate(self, method: int, body: bytes) -> bytes | None:
        if method == rpc.Observation:
            from pal.shared.native_observations import post_core_observation
            if post_core_observation(os.environ["PAL_PLUGIN_STATE"], body.decode()):
                return b""
        return None

    async def close(self) -> None:
        pass

    def run(self) -> None:
        """Use --describe at package build time, never to discover a lazy attachment."""
        if sys.argv[1:] == ["--describe"]:
            sys.stdout.buffer.write(self.describe() + b"\n")
            return
        asyncio.run(self.serve())

    async def serve(self, fd: int = 3) -> None:
        os.set_inheritable(fd, False)
        reader, writer = await asyncio.open_connection(sock=socket.socket(fileno=fd))
        try:
            async with asyncio.TaskGroup() as group:
                await self._exchange(reader, writer, group)
        finally:
            try:
                await self.peers.close()
                await self.close()
            finally:
                writer.close()
                await writer.wait_closed()

    async def _exchange(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter,
                        group: asyncio.TaskGroup) -> None:
        attachment = last = 0
        draining = False
        calls: dict[int, asyncio.Task] = {}
        waiting: dict[int, asyncio.Future] = {}
        pending: dict[bytes, Delivery] = {}
        committed: dict[bytes, Delivery] = {}
        settling: set[bytes] = set()

        async def reply(method: int, serial: int, accepted: bool, body: bytes = b"") -> None:
            writer.write(rpc.respond(method, attachment, serial, accepted, body))
            await writer.drain()

        async def settle(method: int, serial: int, token: bytes) -> None:
            # A commit refusal leaves exactly one legal follow-up, Abort. ACK
            # and Abort are terminal even if cleanup fails. Never replay either.
            owner = committed if method == rpc.Acknowledge else pending
            handle = owner[token]
            accepted = False
            try:
                if method == rpc.Commit:
                    await handle.commit()
                    committed[token] = owner.pop(token)
                elif method == rpc.Abort:
                    await handle.abort()
                else:
                    await handle.acknowledge()
                accepted = True
            except Exception as error:
                print(f"{self.name} delivery failed at {method} ({type(error).__name__})", file=sys.stderr)
            finally:
                if method != rpc.Commit:
                    del owner[token]
                settling.discard(token)
            await reply(method, serial, accepted)

        async def invoke(serial: int, handler: Handler, data: dict[str, Any], delegated: bool) -> None:
            method, destination = rpc.Invoke, serial

            async def ask(prompt):
                from pal.execution.native_approval import Decision, Prompt
                nonlocal method, destination
                if (not isinstance(prompt, Prompt) or method != rpc.Invoke or serial in waiting
                        or calls.get(serial) is not asyncio.current_task()):
                    return Decision.CANCELLED
                value = b"approval:" + _encode([prompt.text, prompt.expires_at])
                if len(value) > 1048576:
                    return Decision.UNAVAILABLE
                waiter = waiting[serial] = asyncio.get_running_loop().create_future()
                # Hand the invocation back to the Hub. Only its private resume
                # frame can complete this await. The next reply consumes that frame.
                destination = 0
                await reply(rpc.Invoke, serial, False, value)
                destination, answer = await waiter
                method = rpc.Decision
                return Decision(answer)

            binding = _consent.set(ask if delegated else None)
            try:
                if self.delegate_original(data["alias"], data["arguments"]):
                    await reply(method, destination, True, b"original.v1")
                    return
                result = await self.call(data, handler)
                if result.delivery is not None:
                    token = str(serial)
                    pending[token.encode()] = result.delivery
                payload = result.payload()
                if result.delivery is not None:
                    payload["delivery_token"] = token
                content = _encode(payload)
                if len(content) > 1048576:
                    raise ValueError("result exceeds Portal frame budget")
                await reply(method, destination, True, content)
            except asyncio.CancelledError:
                if destination:
                    await reply(method, destination, False, b"cancelled_check_effect")
                raise
            except (BrokenPipeError, ConnectionResetError):
                raise
            except Exception:
                # Never reflect credentials, private paths or raw tracebacks.
                # The handler has run. No replay is safe without reconciliation.
                reservation = pending.pop(str(serial).encode(), None)
                if reservation is not None:
                    await reservation.abort()
                if destination:
                    await reply(method, destination, False, b"handler_failed_check_effect")
            finally:
                _consent.reset(binding)
                waiting.pop(serial, None)
                calls.pop(serial, None)

        async def operation(method: int, serial: int, data: bytes) -> None:
            try:
                payload = await self.operate(method, data)
                await reply(method, serial, payload is not None, payload or b"")
            except asyncio.CancelledError:
                await reply(method, serial, False, b"cancelled")
                raise
            except (BrokenPipeError, ConnectionResetError):
                raise
            except Exception as error:
                await reply(method, serial, False, type(error).__name__.encode())
            finally:
                calls.pop(serial, None)

        while True:
            head = await reader.readexactly(32)
            size, = struct.unpack_from("<I", head, 20)
            if size > 2 * 1024 * 1024 - len(head):
                raise ValueError("oversized Portal frame")
            packet = head + await reader.readexactly(size)
            if head.startswith(b"PTS1"):
                self.peers.event_receipt(packet)
                continue
            method, identity, ticket, body = rpc.unpack(packet)
            if ticket <= last or (attachment and identity != attachment):
                raise ValueError("stale Portal request")
            last = ticket
            if not attachment:
                if method != rpc.Handshake or body != self.name.encode():
                    raise ValueError("incorrect plugin identity")
                attachment = identity
                self.peers.bind(identity, writer)
                await reply(method, ticket, True, body)
                continue
            # A hot detach probes application state too. The final host drain
            # must still let close() reap jobs after call and receipt settlement.
            idle = not calls and not pending and not committed and self.peers.idle()
            if method == rpc.Describe:
                await reply(method, ticket, True, self.describe())
            elif method == rpc.Links and not draining:
                await reply(method, ticket, True, await self.peers.receive(body, attachment))
            elif method == rpc.ProbeIdle:
                try:
                    # Empty probes are for an explicit detach. Automatic eviction
                    # must also account for work on direct peer streams.
                    if body and (not body.isdigit() or len(body) > 5 or not 1 <= int(body) <= 86400):
                        raise ValueError("Invalid idle interval")
                    allowed = idle and await self.probe_idle() is True and self.peers.idle(int(body or b"0"))
                except Exception as error:
                    print(f"{self.name} failed to report readiness ({type(error).__name__})", file=sys.stderr)
                    await reply(method, ticket, False)
                else:
                    await reply(method, ticket, True, _encode(allowed))
            elif method == rpc.Drain:
                if not idle:
                    print(f"Cannot drain {self.name}, calls={len(calls)} pending={len(pending)} "
                          f"committed={len(committed)} peer_idle={self.peers.idle()}", file=sys.stderr)
                draining = idle
                await reply(method, ticket, idle)
            elif method == rpc.Shutdown and draining and idle:
                await reply(method, ticket, True)
                return
            elif method == rpc.Invoke and not draining:
                if len(calls) + len(pending) + len(committed) >= 28:
                    await reply(method, ticket, False, b"busy")
                    continue
                data = json.loads(body)
                row = self.resolve(data)
                if row is None or row[0]["canonical"] != data["canonical"]:
                    await reply(method, ticket, False, b"unknown_tool")
                    continue
                args = data["arguments"]
                try:
                    error = next(row[1].iter_errors(args), None)
                    invalid = _argument_error(error) if error is not None else None
                except Exception as exc:
                    # A broken reference or validator is a provider fault.
                    # The handler has not run and other tickets are unaffected.
                    print(f"{self.name} input schema unavailable ({type(exc).__name__})", file=sys.stderr)
                    await reply(method, ticket, False, b"schema_unavailable")
                    continue
                if invalid is not None:
                    await reply(method, ticket, False, invalid)
                    continue
                calls[ticket] = group.create_task(invoke(ticket, row[2], data, row[0]["consent"] == "on_request"))
                # Let the task enter its cancellation handler before processing
                # a Cancel frame that is already buffered behind this Invoke.
                await asyncio.sleep(0)
            elif method == rpc.Decision and not draining:
                value = json.loads(body)
                if value["op"] == "resume":
                    future = waiting.pop(value["serial"], None)
                    if future is None or future.done():
                        await reply(method, ticket, False, b"stale_consent")
                    else:
                        future.set_result((ticket, value["decision"]))
                        await asyncio.sleep(0)
                elif value["op"] == "policy":
                    request = value["call"]
                    row = self.resolve(request)
                    allowed = (row is not None and row[0]["canonical"] == request["canonical"]
                               and row[0]["requires_approval"] is True
                               and row[1].is_valid(request["arguments"]) and self.authorize(request) is True)
                    await reply(method, ticket, True, _encode(allowed))
                elif value["op"] == "present" and len(calls) < 28:
                    calls[ticket] = group.create_task(operation(method, ticket, body))
                    await asyncio.sleep(0)
                else:
                    await reply(method, ticket, False)
            elif method == rpc.Cancel:
                task = calls.get(int(body))
                await reply(method, ticket, bool(task and task.cancel()))
            elif method in (rpc.Commit, rpc.Abort, rpc.Acknowledge):
                owner = committed if method == rpc.Acknowledge else pending
                if body in settling or body not in owner:
                    await reply(method, ticket, False, b"operation_not_admitted")
                    continue
                settling.add(body)
                group.create_task(settle(method, ticket, body))
            elif not draining and method not in (rpc.Handshake, rpc.Commit, rpc.Abort, rpc.Acknowledge, rpc.Shutdown):
                if len(calls) >= 28:
                    await reply(method, ticket, False, b"busy")
                else:
                    calls[ticket] = group.create_task(operation(method, ticket, body))
                    await asyncio.sleep(0)
            else:
                await reply(method, ticket, False, b"operation_not_admitted")
