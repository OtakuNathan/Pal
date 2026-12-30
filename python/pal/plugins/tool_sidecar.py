"""Compile one plugin's Python decorators to the language-neutral Portal contract."""
from __future__ import annotations

from contextlib import nullcontext
from contextvars import ContextVar
import asyncio
import inspect
import json
import os
from pathlib import Path
from types import SimpleNamespace
from typing import Any, Awaitable, Callable
import uuid

from pal.execution import native_tool_facet as facet
from pal.execution.native_search_rank import build_rank_manifest
from pal.execution.discovery_terms import search_domain_catalog
from pal.plugins.native_controls import Callbacks
from pal.shared.facet_publication import FacetService
from pal.plugins.sidecar import Plugin, Result, Delivery, Handler, _encode, rpc
from pal.plugins_builtin.native_service_guard import private_attachment


def tool_record(desc: facet.FacetToolDescriptor, record: dict) -> dict[str, Any]:
    execution = record["execution"]
    row = {
        "is_parallel_safe": desc.is_parallel_safe, "lifecycle_access": desc.lifecycle_access,
        "alias": desc.alias, "canonical": desc.canonical, "mode": desc.mode, "domain": desc.domain,
        "module_id": desc.module_id, "namespace": desc.namespace, "family": desc.family,
        "description": desc.description, "summary": desc.summary or desc.description, "tags": list(desc.tags),
        "input_schema": desc.input_schema, "context_purpose": desc.context_purpose,
        "requires_approval": desc.requires_approval, "consent": desc.consent,
        "effect": execution["effect_kind"], "retry_policy": execution["retry_policy"],
        "use_when": record["use_when"], "do_not_use_when": record["do_not_use_when"],
        "examples": list(record.get("examples") or ()), "next_tool_hints": facet.success_hint_declarations(desc),
        "search_contract": {key: record[key] for key in ("use_when", "do_not_use_when", "input_contract", "execution", "tags") if key in record},
    }
    if record.get("search_domain_aliases"):
        aliases = search_domain_catalog({desc.alias: record})[desc.domain]["aliases"]
        if aliases:
            row["domain_aliases"] = aliases
    if desc.echo_tag:
        row["echo_tag"] = desc.echo_tag
    if desc.output_schema is not None:
        row["output_schema"] = desc.output_schema
    if desc.mode == "direct" and desc.provider_schema is not None:
        row["provider_schema"] = desc.provider_schema
    return row


async def _resolved(value):
    return await value if inspect.isawaitable(value) else value


def reservation(handle: facet.FacetDeliveryHandle) -> Delivery:
    async def commit():
        if handle.commit and await _resolved(handle.commit()) is not True:
            raise RuntimeError("delivery commit refused")

    async def abort():
        if handle.abort and await _resolved(handle.abort()) is False:
            raise RuntimeError("delivery abort refused")

    async def acknowledge():
        if handle.acknowledge and await _resolved(handle.acknowledge()) is False:
            raise RuntimeError("delivery acknowledgement refused")

    return Delivery(commit, abort, acknowledge)


# The host snapshots active peer names and reply bindings at invocation.
# The request may outlive other tasks inside this attachment, never its generation.
active_invocation: ContextVar[dict] = ContextVar("active_invocation")


class ToolProcess(Plugin):
    def __init__(self, name: str, state: Path, register: Callable, *, transforms: dict | None = None,
                 destinations: tuple[str, ...] = (), continuous: bool = False,
                 defer: Callable[[Callable[[], Awaitable[None]]], object] | None = None):
        super().__init__(name)
        self.root = state
        self.scope = uuid.uuid4().hex
        self.bindings = SimpleNamespace(tools={}, controls={})
        self.transforms = transforms or {}
        self.destinations = destinations
        self.policy = None
        self.deadline_service: str | None = None
        self.deadline_adapter: Callable | None = None

        def add(desc, handler):
            if desc.alias in self.bindings.tools or not callable(handler):
                raise ValueError(f"Invalid binding for {desc.alias}")
            self.bindings.tools[desc.alias] = SimpleNamespace(descriptor=desc, handler=handler)

        def policy(callback):
            if self.policy is not None or not callable(callback):
                raise ValueError("Invalid policy")
            self.policy = callback

        token = private_attachment.set((state, name))
        try:
            self.session: facet.FacetToolSession = register(add, state, policy)
        finally:
            private_attachment.reset(token)
        self.event_port = None
        if defer is not None:
            # In an existing observer loop the parent scope owns teardown,
            # including a failure while compiling a newly registered action.
            defer(self.close)
            self._bind(name, destinations, continuous)
            return
        # This is the synchronous process entry, before the SDK loop is created.
        # Refusal during contract binding must still release an attached Manager.
        try:
            self._bind(name, destinations, continuous)
        except BaseException:
            asyncio.run(self.close())
            raise

    def _bind(self, name: str, destinations: tuple[str, ...], continuous: bool) -> None:
        from pal.plugins.event_sidecar import EventPort
        self.event_port = EventPort(self.session.events) if self.session.observations or self.session.events else None
        self.capabilities: dict[str, Any] = {}
        publication = self.session.publication
        if isinstance(publication, FacetService):
            self.peers.services[publication.topic] = publication.serve
        elif publication:
            self.peers.services[publication.topic] = self._publication
        if self.session.observer:
            self.peers.required.add(self.session.observer.topic)
        self._publications: dict[str, tuple[int, int, facet.FacetPublication]] = {}
        self.views: dict[int, tuple[Plugin, Any, Any]] = {}
        dynamic = self.session.projection.aliases if self.session.projection else frozenset()
        self.initial_view = {key: self.bindings.tools.pop(key) for key in dynamic}
        records = {k: v for k, v in self.session.search_records.items() if k not in dynamic}
        for alias, item in sorted(self.bindings.tools.items()):
            if alias not in records:
                raise ValueError("tool has no search rank record: " + alias)
            row = tool_record(item.descriptor, records[alias])

            if alias in self.transforms:
                row["isolated_transform"] = self.transforms[alias]
            self.tool(**row)(item.handler)
        if records:
            self.capabilities["search_rank"] = build_rank_manifest(1, records)
        if self.session.developer_guides:
            self.capabilities["developer_guides"] = [vars(guide) for guide in self.session.developer_guides]
        s = self.session
        if s.control_commands or s.control_action_handlers or s.control_interactions:
            callbacks = Callbacks(1, s.control_commands, tuple(s.control_action_handlers.items()), s.control_interactions,
                                  s.review_wake, s.review_tool)
            self.capabilities["controls"] = callbacks.describe(name)
            self.bindings.controls[f"pal.plugins_builtin.{name}.native_tools"] = callbacks
        if destinations:
            self.capabilities["turn_destinations"] = list(destinations)
        if s.review_wake or s.deadline:
            self.capabilities["deadline"] = sorted(s.deadline.writes) if s.deadline else []
        for key, enabled in {
            "continuous": continuous or s.observations or s.events or s.deadline or s.review_wake,
            "artifacts": s.artifacts, "projection": s.projection,
        }.items():
            if enabled:
                self.capabilities[key] = True

        if self.event_port is not None:
            self.capabilities["post_events"] = "origin.v1" if s.observations else "notice.v1"

    async def _publication(self, _consumer: str, request: bytes) -> bytes:
        if not 1 <= len(request) <= 20 or not request.isdigit():
            raise ValueError("Invalid declaration revision")
        session = self.views[int(request)][2] if self.session.projection else self.session
        return session.publication.payload.encode()

    async def publication_scope(self, data: dict[str, Any]):
        observer = self.session.observer
        if observer is None:
            return nullcontext
        # Only import the immutable sources authorized in this call's snapshot.
        # Reuse an existing object so live edits on surviving declarations persist.
        async def fetch(name: str):
            client = self.peers.client(observer.topic, name)
            revision = data["peer_revisions"][name]
            key = (client.link, revision)
            cached = self._publications.get(name)
            if not cached or cached[:2] != key:
                blob = await client.call(str(revision).encode())
                cached = self._publications.get(name)
                if not cached or cached[:2] != key:
                    cached = (*key, facet.FacetPublication(observer.topic, blob.decode()))
                    self._publications[name] = cached
            return name, cached[2]

        names = data["peers"].get(observer.topic, ())
        for name in self._publications.keys() - set(names):
            del self._publications[name]
        sources = dict(await asyncio.gather(*(fetch(name) for name in names)))
        own = self.session.publication
        if own and own.topic == observer.topic:
            sources[self.name] = own
        return observer.bind(sources)

    def deadline_binding(self, service: str, adapter: Callable) -> None:
        if not self.session.deadline or self.deadline_service or not callable(adapter):
            raise ValueError("Missing or duplicate deadline callback")
        self.peers.required.add(service)
        self.capabilities["deadline_peer"] = service
        self.deadline_service, self.deadline_adapter = service, adapter

    def deadline_scope(self):
        if self.deadline_service:
            try:
                self.peers.client(self.deadline_service)
            except LookupError:
                return nullcontext()
            return self.session.deadline.scope()
        return nullcontext()

    async def _exchange(self, reader, writer, group):
        if self.session.manager_exit is None:
            return await super()._exchange(reader, writer, group)

        async def supervise():
            code = await self.session.manager_exit()
            raise RuntimeError(f"Owned Manager exited ({code})")

        watcher = group.create_task(supervise())
        try:
            await super()._exchange(reader, writer, group)
        finally:
            watcher.cancel()

    def describe(self):
        manifest = {**json.loads(super().describe()), **self.capabilities}
        # The native handshake checks ordered JSON. Keep the ABI marker last.
        if manifest["tools"] or manifest.get("projection"):
            manifest.pop("tool_result_api", None)
            manifest["tool_result_api"] = 3
        return _encode(manifest)

    def authorize(self, data):
        from copy import deepcopy
        if not self.policy:
            return False
        try:
            tool = self.bindings.tools[data["alias"]].descriptor
            ctx = dict(runtime_root=str(self.root), turn_id=data["turn"], call_id=data["call"],
                       alias=data["alias"], canonical=data["canonical"], mode=data["mode"],
                       round_index=data["round"], call_index=data["index"], batch_size=data["count"])
            return self.policy(deepcopy(tool), data["arguments"], ctx) is True
        except Exception:
            return False

    async def call(self, data: dict[str, Any], handler: Handler) -> Result:
        alias = data["alias"]
        ctx = dict(runtime_root=str(self.root), turn_id=data["turn"], call_id=data["call"],
                   alias=alias, canonical=data["canonical"], mode=data["mode"], round_index=data["round"],
                   call_index=data["index"], batch_size=data["count"])
        row = self.resolve(data)
        if row and row[0]["consent"] == "on_request":
            from pal.plugins.sidecar import request_approval
            ctx["request_approval"] = request_approval
        if alias in self.transforms and "transform" in data:
            ctx["transform"] = (data["transform"]["ok"], data["transform"]["text"])
        if "peers" in data:
            ctx["available_services"] = frozenset(data["peers"])
        if alias in self.destinations and "destinations" in data:
            origin, routes = data["destinations"]
            ctx["turn_destinations"] = (tuple(origin), tuple(tuple(r) for r in routes))
        if "origin" in data and self.event_port is not None and self.session.observations:
            ctx["offer_observation"] = self.event_port.offer(data["origin"])
        token = facet.private_call_scope.set((str(self.root), data["turn"], self.scope))
        current = {key: data[key] for key in ("turn", "peers", "source_channel", "destinations") if key in data}
        request = active_invocation.set(current)
        try:
            scope = await self.publication_scope(data)
            with scope(), self.deadline_scope():
                result = await _resolved(handler(data["arguments"], ctx))
        finally:
            current.clear()
            active_invocation.reset(request)
            facet.private_call_scope.reset(token)
            ctx.pop("offer_observation", None)
        try:
            if not isinstance(result, facet.FacetToolOutcome):
                return Result("The plugin returned an invalid tool outcome. Check the affected state before retrying.",
                              "unknown", ok=False, retry="reconcile_first", metadata={"code": "invalid_tool_outcome"})
            return self.receipt(result, alias, data)
        except BaseException:
            if result.delivery and result.delivery.abort:
                await _resolved(result.delivery.abort())
            raise

    def receipt(self, result, alias: str, data: dict) -> Result:
        if result.transform is not None:
            if (alias not in self.transforms or "transform" in data or result.delivery or result.receipt
                    or result.ok or result.contexts or result.captures or result.meta or result.model_metadata or result.affordances):
                raise ValueError("Invalid transform")
            return Result("", "none", ok=False, detail={"transform": result.transform})
        if result.receipt:
            kind, effect, retry = result.receipt.as_tuple(result.ok)
        elif result.ok:
            kind, effect, retry = "complete", "none", None
        else:
            kind, effect, retry = "failed", "unknown", "reconcile_first"
        view = self.views.get(data.get("revision"))
        table = self.bindings if not view else SimpleNamespace(tools={**self.bindings.tools, **view[1]})
        facts = facet._public_fields(table, result, alias)
        text = facts.pop("status_text", "")
        details = {"kind": kind, "status": result.status or ("ok" if result.ok else "error"),
                   "stop": result.stop_after_batch, "finalize": result.finalization_required,
                   "stagnation_text": result.stagnation_text, "stagnation_structured": result.stagnation_structured_json}
        if result.session_output_chars is not None:
            details["session_output_chars"] = result.session_output_chars
        if self.session.observations and self.event_port is not None:
            details["released_origins"] = self.event_port.drop()
        if result.contexts:
            details["contexts"] = [c.as_tuple() for c in result.contexts]
        if result.refresh_projection:
            if not self.session.projection or result.delivery or result.captures:
                raise ValueError("Invalid projection change")
            details["refresh"] = True
        if result.captures:
            if not result.delivery or any(ref.origin_call_id != data["call"] for ref in result.captures):
                raise ValueError("Unbound capture")
            details["captures"] = [[ref.snapshot_id, ref.digest, ref.size_bytes, ref.coverage] for ref in result.captures]
        return Result(result.content, effect, reservation(result.delivery) if result.delivery else None,
                      result.ok, result.structured, retry, facts or None, details, meta=text)

    def resolve(self, data):
        static = super().resolve(data)
        if static is not None:
            return static
        view = self.views.get(data.get("revision"))
        return view[0].resolve(data) if view else None

    def project(self, request: dict[str, Any]) -> bytes:
        if not self.session.projection:
            raise ValueError("Provider has no dynamic projection")
        if "release" in request:
            self.views.pop(request["release"])
            return b""
        key = request["revision"]
        if key in self.views or len(self.views) >= 32:
            raise ValueError("Projection generation unavailable")
        if not self.views:
            dynamic = self.initial_view
            session = self.session
        else:
            dynamic = {}

            def register(desc, handler):
                if desc.alias in dynamic or not callable(handler):
                    raise ValueError("Duplicate view alias")
                dynamic[desc.alias] = SimpleNamespace(descriptor=desc, handler=handler)
            session = self.session.projection.refresh(register)
        records = {k: session.search_records[k] for k in dynamic}
        image = Plugin(self.name)
        for alias, item in sorted(dynamic.items()):
            if alias in self.bindings.tools or item.descriptor.mode != "indirect":
                raise ValueError("Projection can add only new indirect tools")
            row = tool_record(item.descriptor, records[alias])
            image.tool(**row)(item.handler)
        value = json.loads(image.describe())
        value["search_rank"] = build_rank_manifest(1, records)
        payload = _encode(value)
        self.views[key] = image, dynamic, session
        return payload

    def idle(self):
        return (self.event_port is None or self.event_port.idle()) and (not self.session.probe_idle or self.session.probe_idle() is True)

    async def operate(self, method: int, body: bytes) -> bytes | None:
        if method == rpc.Configure and self.event_port is not None:
            config = json.loads(body)
            if config["op"] == "withdraw_events":
                await self.event_port.withdraw(config)
                return b"withdrawn"
            if config["op"] == "events":
                self.event_port.connect(self.peers)
                return b""
        if method == rpc.Task and self.event_port is not None:
            return self.event_port.dispatch(json.loads(body))
        if method == rpc.Projection:
            return self.project(json.loads(body))
        if method == rpc.Deadline and self.deadline_service and self.deadline_adapter:
            from pal.plugins.peers import Client
            client: Client = self.peers.client(self.deadline_service)
            routes = tuple(tuple(route) for route in json.loads(body))
            with self.deadline_scope():
                delay = await self.session.deadline.invoke(self.deadline_adapter(client), routes)
            if type(delay) is int and 0 <= delay < 2**31:
                return str(delay).encode()
            return None
        if method == rpc.Text:
            from pal.plugins.native_text_mailbox import take_text_request, settle_text_request
            query = json.loads(body)
            if len(query) == 1:
                return _encode(take_text_request(query[0]))
            if len(query) == 3 and settle_text_request(query[0], query[1], tuple(query[2])) == 1:
                return b""
            return None
        if method == rpc.Control:
            value = json.loads(body)
            if value["owner"] != self.name:
                return None
            value["binding"] = 1  # Public generation checked by the host before routing.
            if loan := value.get("text_loan"):
                token, link = loan
                with self.peers.descriptor(link) as reader, self.peers.descriptor(link) as writer:
                    value["text_loan"] = [token, reader.fileno(), writer.fileno()]
                    response = await facet._control(self.bindings, json.dumps(value))
            else:
                response = await facet._control(self.bindings, json.dumps(value))
            return response.encode() if response else None
        return await super().operate(method, body)

    async def close(self):
        if self.event_port is not None:
            self.event_port.close()
        if self.session.close:
            await _resolved(self.session.close())


def serve_plugin(name, register, **kwargs):
    ToolProcess(name, Path(os.environ["PAL_PLUGIN_STATE"]), register, **kwargs).run()
