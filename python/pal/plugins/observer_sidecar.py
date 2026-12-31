"""Portal entry point for a detachable raii.v1 observer."""
from __future__ import annotations

from collections.abc import Callable
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import tomllib

from pal.plugins.observer_contract import observer_ports
from pal.plugins.observer_scope import ObserverScope
from pal.plugins.sidecar import Plugin, _encode, rpc
from pal.plugins_builtin.emotion_contract import TOPIC, publish_renderer


class Observer(Plugin):
    def __init__(self, directory: Path, state: Path, inspections: tuple[str, ...] = ()):
        self.directory = directory
        self.inspections = inspections
        self.inspector = None
        declaration = tomllib.loads((directory / "plugin.toml").read_text())
        super().__init__(declaration["plugin_id"])
        self.scope = ObserverScope(state, self.name, declaration["entrypoint"], declaration["version"],
                                   tuple(declaration.get("requires_plugins", ())), bool(observer_ports(declaration)))
        if self.scope.emotion_port:
            self.peers.services[TOPIC] = publish_renderer(self.receivers).serve

    def receivers(self):
        if self.scope.receivers is None:
            raise LookupError("Renderer unavailable")
        return self.scope.receivers()

    def bind_inspections(self, provider: object) -> None:
        """Only the named, indirect diagnostics of the observer's own handle."""
        from pal.core.module_registry import MODULE_TIER_DETACHABLE
        from pal.plugins.tool_sidecar import ToolProcess
        from pal.plugins_builtin.native_tool_support import mount_native_tool_provider

        def register(add, _state, _policy):
            return mount_native_tool_provider(
                add, provider, module_id=self.name, lifecycle_scope=MODULE_TIER_DETACHABLE,
                detachable=True, actions=self.inspections,
            )

        inspector = ToolProcess(self.name, self.scope.runtime_root, register, defer=self.scope.defer)
        for alias, binding in inspector.bindings.tools.items():
            tool = binding.descriptor
            effect = inspector.session.search_records[alias]["execution"]["effect_kind"]
            if tool.mode != "indirect" or tool.namespace != "introspection" or effect not in {"none", "local_read"}:
                raise ValueError("Observer inspection must be an indirect local read")
        self.inspector = inspector

    def describe(self) -> bytes:
        source = self.inspector.describe() if self.inspector else super().describe()
        manifest = {**json.loads(source), **self.peers.declare(), "observations": True}
        if "tool_result_api" in manifest:
            manifest["tool_result_api"] = manifest.pop("tool_result_api")
        return _encode(manifest)

    def resolve(self, data):
        return self.inspector.resolve(data) if self.inspector else super().resolve(data)

    async def call(self, data, handler):
        if self.inspector:
            return await self.inspector.call(data, handler)
        return await super().call(data, handler)

    async def serve(self, fd: int = 3) -> None:
        try:
            self.scope.prepare(self.directory)
            if self.inspections:
                if not self.scope.handle or not self.scope.handle.introspection_provider:
                    raise ValueError("Missing observer introspection provider")
                self.bind_inspections(self.scope.handle.introspection_provider)
            if self.scope.emotion_port and not self.scope.receivers:
                raise RuntimeError("Missing renderer registration")
        except BaseException:
            await self.close()
            raise
        await super().serve(fd)

    async def operate(self, method: int, body: bytes) -> bytes | None:
        if method == rpc.Observation:
            value = json.loads(body)
            self.scope.receive(value["topic"], value["event"], value.get("state"))
            return b""
        return await super().operate(method, body)

    async def close(self) -> None:
        ok, failure = await self.scope.close()
        if not ok:
            raise RuntimeError(failure)


def run(source: str, *, inspections: tuple[str, ...] = (), prototype: Callable[[], object] | None = None) -> None:
    directory = Path(source).resolve(strict=True).parent
    if bool(inspections) != (prototype is not None):
        raise ValueError("An observer with inspections needs a hardware-free prototype")
    if sys.argv[1:] == ["--describe"]:
        import asyncio
        with TemporaryDirectory() as root:
            observer = Observer(directory, Path(root), inspections)
            try:
                if prototype:
                    observer.bind_inspections(prototype())
                observer.run()
            finally:
                asyncio.run(observer.close())
        return
    Observer(directory, Path(os.environ["PAL_PLUGIN_STATE"]), inspections).run()
