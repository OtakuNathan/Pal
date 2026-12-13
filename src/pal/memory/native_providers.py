"""L3 publication and selected identity owned by the native memory directory.

Python retains provider instances as opaque generation payloads. It does not
keep a parallel name index or choose a fallback when the selected provider is
absent. The adapter lock protects exact payload association, not plugin work.
"""
from __future__ import annotations

from threading import RLock
from pathlib import Path
import os
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.memory.backend_contracts import GenerationBindingPort
from pal.memory.contracts import L3ProviderPort, L3ProviderResolver
from pal.memory.repository import L3ProviderSelector
from pal.shared.registration import RegistrationKey


Receipt = tuple[int, int, int]
View = tuple[int, tuple[tuple[str, int, int], ...]]
BindingReceipt = tuple[int, int, int, int, str, str]
BindingBegin = tuple[str, str, str, str, int, int, bytes]
BindingSettlement = tuple[BindingReceipt, bool, str, str, str, bytes, bool]


class _Directory(Protocol):
    def validate(self, provider_id: str) -> Receipt: ...
    def claim(self, value: tuple[str, int]) -> Receipt: ...
    def release(self, value: tuple[str, int]) -> Receipt: ...
    def lookup(self, provider_id: str) -> Receipt: ...
    def read(self) -> View: ...
    def selection(self) -> tuple[int, str]: ...
    def adopt(self, value: tuple[str, bool]) -> tuple[int, str]: ...
    def committed(self, facts: tuple[str, str, str, str]) -> tuple[int, bool]: ...
    def bound(self, facts: tuple[str, str, str, bool]) -> tuple[int, bool]: ...
    def binding(self) -> BindingReceipt: ...
    def begin_binding(self, value: BindingBegin) -> BindingReceipt: ...
    def settle_binding(self, value: BindingSettlement) -> BindingReceipt: ...


class _CatalogIdentity(Protocol):
    def observe(self, value: tuple[bytes, bool]) -> int: ...


class _Module(Protocol):
    L3_DIRECTORY_ENABLED: int
    def L3Directory(self, version: int) -> _Directory: ...
    def L3CatalogIdentity(self, version: int) -> _CatalogIdentity: ...


class NativeL3DirectoryRefusal(RuntimeError):
    def __init__(self, code: int) -> None:
        self.code = code
        super().__init__(f"native L3 directory refused (code={code})")


def _check(code: int) -> None:
    if code != 0:
        raise NativeL3DirectoryRefusal(code)


class NativeL3CatalogIdentity:
    """Native scope stores filesystem identity; no Python shadow path."""

    def __init__(self, owner: _CatalogIdentity) -> None:
        self._owner = owner

    def _observe(self, path: Path, *, record: bool) -> None:
        code = self._owner.observe((os.fsencode(path), record))
        if code == 2:
            raise ValueError("L3 publication cannot replace the committed Memory catalog")
        if code != 0:
            raise RuntimeError(f"native L3 catalog identity refused (code={code})")

    def validate(self, path: Path) -> None:
        self._observe(path, record=False)

    def record(self, path: Path) -> None:
        self._observe(path, record=True)


class NativeL3ProviderSelector(L3ProviderSelector):
    def __init__(self, owner: _Directory, resolver: L3ProviderResolver) -> None:
        self._owner = owner
        self.resolver = resolver

    @property
    def active_provider_id(self) -> str:
        code, value = self._owner.selection()
        _check(code)
        return value

    def _adopt(self, provider_id: str) -> None:
        code, selected = self._owner.adopt((provider_id, False))
        _check(code)
        if selected != provider_id:
            raise RuntimeError("native L3 selection receipt mismatch")

    def adopt_default(self, provider_id: str) -> None:
        code, _ = self._owner.adopt((provider_id, True))
        _check(code)


    def is_committed(self, provider_id: str, generation_id: str, *,
                     catalog_provider: str, catalog_generation: str) -> bool:
        code, ready = self._owner.committed((provider_id, generation_id, catalog_provider, catalog_generation))
        _check(code)
        return ready

    def is_bound(self, provider_id: str, generation_id: str, *,
                 repository_generation: str, backend_ready: bool) -> bool:
        code, ready = self._owner.bound((provider_id, generation_id, repository_generation, backend_ready))
        _check(code)
        return ready


class NativeL3PluginRegistry:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        failure = "native L3 directory/catalog contract unavailable"
        factory = bind_native_factory(lambda: ((native.L3_DIRECTORY_ENABLED,), native.L3Directory), (4,), failure)
        self._catalog_factory = bind_native_factory(lambda: ((), native.L3CatalogIdentity), (), failure)
        self._owner = factory(2)
        self._payloads: dict[int, L3ProviderPort] = {}
        self._next_payload = 1
        self._binding_lock = RLock()

    def selector(self) -> NativeL3ProviderSelector:
        return NativeL3ProviderSelector(self._owner, self.require)

    def catalog_identity(self) -> NativeL3CatalogIdentity:
        return NativeL3CatalogIdentity(self._catalog_factory(1))

    def owns_selector(self, selector: L3ProviderSelector | None) -> bool:
        return isinstance(selector, NativeL3ProviderSelector) and selector._owner is self._owner

    @staticmethod
    def _check_binding(receipt: BindingReceipt) -> None:
        code = receipt[0]
        if code == 1:
            raise RuntimeError("L3 selection requires a committed memory generation")
        if code != 0:
            reason = {2: "busy", 3: "stale", 4: "exhausted", 5: "foreign owner",
                      6: "catalog changed", 7: "repository binding mismatch",
                      8: "backend not ready"}.get(code, f"code={code}")
            raise RuntimeError(f"native L3 generation binding refused: {reason}")

    def _abort_binding(self, identity: BindingReceipt) -> None:
        result = self._owner.settle_binding((identity, False, "", "", "", b"", False))
        self._check_binding(result)
        if result != identity:
            raise RuntimeError("native L3 abort receipt mismatch")

    def _begin_binding(self, request: BindingBegin) -> BindingReceipt:
        provider, generation, _, _, mount, payload, _ = request
        expected = (mount, payload, provider, generation)
        with self._binding_lock:
            prior = self._owner.binding()
            self._check_binding(prior)
            try:
                receipt = self._owner.begin_binding(request)
                self._check_binding(receipt)
                if not receipt[1] or receipt[2:] != expected:
                    raise RuntimeError("native L3 binding admission receipt mismatch")
                return receipt
            except BaseException as primary:
                # No provider I/O has started. Only cancel an exact newly
                # admitted binding; never abandon somebody else's operation.
                if not prior[1]:
                    try:
                        current = self._owner.binding()
                        self._check_binding(current)
                        if current[1]:
                            if current[2:] != expected:
                                raise RuntimeError("native L3 admission reconciliation found a foreign binding")
                            self._abort_binding(current)
                    except BaseException as cleanup:
                        primary.add_note(f"L3 binding admission reconciliation failed: {cleanup}")
                raise

    def bind_generation(self, provider_id: str, generation_id: str) -> None:
        # Snapshot the exact module generation. No adapter lock is held
        # while inspecting or invoking the actual provider.
        with self._binding_lock:
            mount, payload = self._lookup(provider_id)
            provider = self._resolve(mount, payload)
        if provider is None:
            raise KeyError(f"unknown l3 provider: {provider_id}")
        port: GenerationBindingPort | None = provider.generation_port
        if port is None:
            raise RuntimeError("L3 selection requires a committed memory generation")
        facts = port.binding_facts(generation_id)
        identity = self._begin_binding((provider_id, generation_id, facts.catalog_provider,
                                        facts.catalog_generation, mount, payload, os.fsencode(facts.catalog_path)))
        try:
            port.bind_generation(generation_id)
            # Observe the actual returned repository and catalog after the
            # callback. A successful callback alone does not prove selection.
            facts = port.binding_facts(generation_id)
            result = self._owner.settle_binding((identity, True, facts.catalog_provider, facts.catalog_generation,
                                                 facts.backend.repository_generation, os.fsencode(facts.catalog_path),
                                                 facts.backend.ready))
            self._check_binding(result)
            if result != identity:
                raise RuntimeError("native L3 binding settlement receipt mismatch")
        except BaseException as primary:
            # Do not replay the provider callback. If the exact operation
            # still exists, close it with a local failure receipt. A consumed
            # receipt is not grounds to retry an external effect.
            try:
                remaining = self._owner.binding()
                self._check_binding(remaining)
                if remaining == identity:
                    self._abort_binding(identity)
                elif remaining[1] == identity[1]:
                    raise RuntimeError("native L3 binding identity changed during reconciliation")
            except BaseException as cleanup:
                primary.add_note(f"L3 binding settlement reconciliation failed: {cleanup}")
            raise

    def _resolve(self, ticket: int, payload: int) -> L3ProviderPort | None:
        if not ticket and not payload:
            return None
        if not ticket or not payload or payload not in self._payloads:
            raise RuntimeError("native L3 directory omitted its exact provider binding")
        return self._payloads[payload]

    def _duplicate(self, ticket: int, payload: int, plugin: L3ProviderPort) -> ValueError:
        current = self._resolve(ticket, payload)
        if current is None:
            raise RuntimeError("native L3 duplicate receipt omitted its owner")
        return ValueError(f"Registration name is already owned ({'self' if current is plugin else 'other'})")

    def _lookup(self, provider_id: str) -> tuple[int, int]:
        code, ticket, payload = self._owner.lookup(provider_id)
        _check(code)
        self._resolve(ticket, payload)
        return ticket, payload

    @property
    def plugins(self) -> dict[str, L3ProviderPort]:
        with self._binding_lock:
            code, rows = self._owner.read()
            _check(code)
            result: dict[str, L3ProviderPort] = {}
            for name, ticket, token in rows:
                plugin = self._resolve(ticket, token)
                if plugin is None or name in result:
                    raise RuntimeError("invalid native L3 directory inventory receipt")
                result[name] = plugin
            return result

    def validate(self, plugin: L3ProviderPort, *, module_id: str) -> None:
        key = RegistrationKey("l3", plugin.provider_id)
        if module_id != f"{key.domain}.{key.name}":
            raise ValueError(f"L3 provider {key.qualified} does not belong to module {module_id}")
        with self._binding_lock:
            code, ticket, payload = self._owner.validate(key.name)
            if code == 1:
                raise self._duplicate(ticket, payload, plugin)
            _check(code)
            if ticket or payload:
                raise RuntimeError("invalid native L3 validation receipt")

    def register(self, plugin: L3ProviderPort) -> None:
        name = RegistrationKey("l3", plugin.provider_id).name
        with self._binding_lock:
            if self._next_payload >= 2**64:
                raise RuntimeError("native L3 binding identity exhausted")
            payload = self._next_payload
            self._next_payload += 1
            self._payloads[payload] = plugin
            try:
                code, ticket, bound = self._owner.claim((name, payload))
                if code == 1:
                    raise self._duplicate(ticket, bound, plugin)
                _check(code)
                if not ticket or bound != payload:
                    raise RuntimeError("invalid native L3 registration receipt")
            except BaseException as primary:
                try:
                    current_ticket, current_payload = self._lookup(name)
                    if current_payload == payload:
                        if self._owner.release((name, current_ticket)) != (0, current_ticket, payload):
                            raise RuntimeError("native L3 registration cleanup receipt refused")
                    self._payloads.pop(payload)
                except BaseException as cleanup:
                    primary.add_note(f"native L3 registration reconciliation failed: {cleanup}")
                raise

    def unregister(self, plugin: L3ProviderPort) -> None:
        name = plugin.provider_id
        with self._binding_lock:
            ticket, payload = self._lookup(name)
            exact = self._resolve(ticket, payload) is plugin
            expected = (0, ticket, payload) if exact else (0, 0, 0)
            try:
                receipt = self._owner.release((name, ticket if exact else 0))
                _check(receipt[0])
                if receipt != expected:
                    raise RuntimeError("invalid native L3 withdrawal receipt")
            except BaseException as primary:
                if exact:
                    try:
                        if self._lookup(name) != (ticket, payload):
                            self._payloads.pop(payload)
                    except BaseException as cleanup:
                        primary.add_note(f"native L3 withdrawal reconciliation failed: {cleanup}")
                raise
            if exact:
                self._payloads.pop(payload)

    def get(self, provider_id: str) -> L3ProviderPort | None:
        with self._binding_lock:
            return self._resolve(*self._lookup(provider_id))

    def require(self, provider_id: str) -> L3ProviderPort:
        plugin = self.get(provider_id)
        if plugin is None:
            raise KeyError(f"unknown l3 provider: {provider_id}")
        return plugin
