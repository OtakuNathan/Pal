from __future__ import annotations

from dataclasses import dataclass, field
from enum import IntEnum
from typing import Mapping, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory

from pal.shared import PromptFragmentProvider


class PromptFragmentRegistryPort(Protocol):
    @property
    def providers(self) -> Mapping[str, PromptFragmentProvider]: ...
    @property
    def by_module(self) -> Mapping[str, list[str]]: ...
    def register(self, provider: PromptFragmentProvider) -> None: ...
    def unregister(self, provider_id: str) -> None: ...
    def unregister_module(self, module_id: str) -> list[str]: ...
    def list_for_prompt(self) -> tuple[PromptFragmentProvider, ...]: ...


@dataclass
class PromptFragmentRegistry:
    providers: dict[str, PromptFragmentProvider] = field(default_factory=dict)
    by_module: dict[str, list[str]] = field(default_factory=dict)

    def register(self, provider: PromptFragmentProvider) -> None:
        existing = self.providers.get(provider.provider_id)
        if existing is provider:
            return
        if existing is not None:
            raise ValueError(
                "prompt fragment provider already registered: "
                f"{provider.provider_id} (owner={existing.module_id}, "
                f"candidate={provider.module_id})"
            )
        self.providers[provider.provider_id] = provider
        bucket = self.by_module.setdefault(provider.module_id, [])
        if provider.provider_id not in bucket:
            bucket.append(provider.provider_id)

    def unregister(self, provider_id: str) -> None:
        provider = self.providers.pop(provider_id, None)
        if provider is None:
            return
        bucket = self.by_module.get(provider.module_id, [])
        if provider_id in bucket:
            bucket.remove(provider_id)

    def unregister_module(self, module_id: str) -> list[str]:
        provider_ids = list(self.by_module.pop(module_id, []))
        for provider_id in provider_ids:
            self.providers.pop(provider_id, None)
        return provider_ids

    def list_for_prompt(self) -> tuple[PromptFragmentProvider, ...]:
        return tuple(self.providers.values())

class RegistryCode(IntEnum):
    OK = 0
    DUPLICATE = 1
    WRONG_OWNER = 2
    INVALID_VERSION = 3


MutationReceipt = tuple[int, str, tuple[str, ...]]
RegistryView = tuple[int, tuple[tuple[str, str], ...], tuple[str, ...]]


class RegistryBinding(Protocol):
    def insert(self, provider: str, module: str) -> MutationReceipt: ...
    def remove(self, provider: str) -> MutationReceipt: ...
    def remove_module(self, module: str) -> MutationReceipt: ...
    def read(self) -> RegistryView: ...


class RegistryModule(Protocol):
    PROMPT_FRAGMENT_REGISTRY_ENABLED: int
    def PromptFragmentRegistry(self, version: int) -> RegistryBinding: ...


class NativePromptFragmentRegistry:
    """Native contribution identities and order; Python binds callbacks only."""

    def __init__(self, module: object) -> None:
        native = cast(RegistryModule, module)
        factory = bind_native_factory(lambda: ((native.PROMPT_FRAGMENT_REGISTRY_ENABLED,), native.PromptFragmentRegistry),
                                      (1,), "native prompt fragment registry unavailable")
        self._owner = factory(1)
        self._callbacks: dict[str, PromptFragmentProvider] = {}

    @staticmethod
    def _check(code: int) -> None:
        if code != RegistryCode.OK:
            raise RuntimeError(f"native prompt fragment registry refused: {RegistryCode(code).name.lower()}")

    def register(self, provider: PromptFragmentProvider) -> None:
        identity, module = provider.provider_id, provider.module_id
        if self._callbacks.get(identity) is provider:
            return
        # Prepare the adapter binding before publishing its native identity.
        # An identity collision is decided by the native registry.
        candidate = {**self._callbacks, identity: provider}
        code, owner, _ = self._owner.insert(identity, module)
        if code == RegistryCode.DUPLICATE:
            raise ValueError("prompt fragment provider already registered: "
                             f"{identity} (owner={owner}, candidate={module})")
        self._check(code)
        self._callbacks = candidate

    def _withdraw(self, receipt: MutationReceipt) -> list[str]:
        code, _, removed = receipt
        self._check(code)
        for identity in removed:
            if self._callbacks.pop(identity, None) is None:
                raise RuntimeError("native prompt fragment callback missing on withdrawal")
        return list(removed)

    def unregister(self, provider_id: str) -> None:
        self._withdraw(self._owner.remove(provider_id))

    def unregister_module(self, module_id: str) -> list[str]:
        return self._withdraw(self._owner.remove_module(module_id))

    def _read(self) -> tuple[dict[str, PromptFragmentProvider], dict[str, list[str]]]:
        code, entries, modules = self._owner.read()
        self._check(code)
        callbacks: dict[str, PromptFragmentProvider] = {}
        by_module: dict[str, list[str]] = {module: [] for module in modules}
        for provider_id, module_id in entries:
            provider = self._callbacks.get(provider_id)
            if (provider_id in callbacks or module_id not in by_module
                    or provider is None or provider.provider_id != provider_id
                    or provider.module_id != module_id):
                raise RuntimeError("native prompt fragment callback identity mismatch")
            callbacks[provider_id] = provider
            by_module[module_id].append(provider_id)
        if callbacks.keys() != self._callbacks.keys():
            raise RuntimeError("native prompt fragment callback inventory mismatch")
        return callbacks, by_module

    @property
    def providers(self) -> Mapping[str, PromptFragmentProvider]:
        return self._read()[0]

    @property
    def by_module(self) -> Mapping[str, list[str]]:
        return self._read()[1]

    def list_for_prompt(self) -> tuple[PromptFragmentProvider, ...]:
        return tuple(self._read()[0].values())
