"""Provider defaults and endpoint differences bound during endpoint assembly."""
from __future__ import annotations

import importlib.util
import hashlib
from collections.abc import Iterable, Iterator, Mapping
from dataclasses import dataclass, field, replace
from pathlib import Path
from types import MappingProxyType

from pal.llm.ir import LLMRequestIR, LLMResponseUpdate, WireShape
from pal.llm.response_blocks import decode_response_blocks, updates_to_blocks
from pal.llm.response_hook_contracts import (
    BoundResponseHooks, ProviderResponseHookContext, ProviderResponseHookError, ResponseNormalizer,
)


@dataclass(frozen=True)
class ProviderResponseHook:
    provider_id: str
    normalize_updates: ResponseNormalizer | None
    native_assembly: str | None = None
    native_shapes: frozenset[WireShape] = frozenset()
    native_omits_unsigned_reasoning: bool = False
    native_private_recovery_replay: bool = False

    def __post_init__(self) -> None:
        key = str(self.provider_id or "").strip().lower()
        if not key or (not callable(self.normalize_updates) and not (
                self.normalize_updates is None and self.native_assembly and self.native_shapes)):
            raise ValueError("provider hook requires an identity and callable normalizer or native assembly")
        object.__setattr__(self, "provider_id", key)


@dataclass(frozen=True)
class EndpointResponseHook:
    endpoint_id: str
    normalize_updates: ResponseNormalizer

    def __post_init__(self) -> None:
        key = str(self.endpoint_id or "").strip()
        if not key or not callable(self.normalize_updates):
            raise ValueError("endpoint hook requires an identity and callable normalizer")
        object.__setattr__(self, "endpoint_id", key)


@dataclass(frozen=True)
class ProviderResponseHookRegistry:
    hooks: Mapping[str, ProviderResponseHook]
    endpoint_hooks: Mapping[str, EndpointResponseHook] = field(default_factory=dict)
    revision: str = "builtin-v1"

    def __post_init__(self) -> None:
        providers = {str(key).strip().lower(): hook for key, hook in self.hooks.items()}
        if len(providers) != len(self.hooks) or any(key != hook.provider_id for key, hook in providers.items()):
            raise ValueError("provider hook keys must be unique and match their identities")
        endpoints = dict(self.endpoint_hooks)
        if any(key != hook.endpoint_id for key, hook in endpoints.items()):
            raise ValueError("endpoint hook key must match its identity")
        object.__setattr__(self, "hooks", MappingProxyType(providers))
        object.__setattr__(self, "endpoint_hooks", MappingProxyType(endpoints))

    @classmethod
    def builtin(cls) -> "ProviderResponseHookRegistry":
        from pal.llm.deepseek_response import normalize_deepseek_blocks

        hook = ProviderResponseHook(
            "deepseek", normalize_deepseek_blocks,
            native_assembly="deepseek_assembly",
            native_shapes=frozenset({WireShape.ANTHROPIC_MESSAGES}),
            native_omits_unsigned_reasoning=True,
            native_private_recovery_replay=True,
        )
        return cls({hook.provider_id: hook})

    @classmethod
    def native_builtin(cls) -> "ProviderResponseHookRegistry":
        # A cold image descriptor, not an imported Python response normalizer.
        hook = ProviderResponseHook(
            "deepseek", None, native_assembly="deepseek_assembly",
            native_shapes=frozenset({WireShape.ANTHROPIC_MESSAGES}),
            native_omits_unsigned_reasoning=True, native_private_recovery_replay=True,
        )
        return cls({hook.provider_id: hook}, revision="native-builtin-v1")

    def native_only(self) -> "ProviderResponseHookRegistry":
        if self.endpoint_hooks or any(not hook.native_assembly or not hook.native_shapes for hook in self.hooks.values()):
            raise ProviderResponseHookError("native model composition refuses Python-only response hooks")
        if all(hook.normalize_updates is None for hook in self.hooks.values()):
            return self
        return ProviderResponseHookRegistry(
            {key: replace(hook, normalize_updates=None) for key, hook in self.hooks.items()},
            revision="native-only:" + self.revision,
        )

    @classmethod
    def load(
        cls, runtime_root: Path, *, defaults: "ProviderResponseHookRegistry | None" = None, native_only: bool = False,
    ) -> "ProviderResponseHookRegistry":
        if native_only:
            result = defaults.native_only() if defaults is not None else cls.native_builtin()
            for root in (Path(runtime_root) / "llm/providers", Path(runtime_root) / "llm/endpoints"):
                if root.is_dir() and any(not path.name.startswith("_") for path in root.rglob("*.py")):
                    raise ProviderResponseHookError("native model composition requires response image hooks, not Python modules")
            return result
        base = defaults if defaults is not None else cls.builtin()
        providers, endpoints = dict(base.hooks), dict(base.endpoint_hooks)
        provider_hooks, provider_revision = _load_hook_files(
            Path(runtime_root) / "llm/providers", "PROVIDER_ID", provider=True)
        endpoint_hooks, endpoint_revision = _load_hook_files(
            Path(runtime_root) / "llm/endpoints", "ENDPOINT_ID")
        providers.update({key: ProviderResponseHook(key, normalizer) for key, normalizer in provider_hooks.items()})
        endpoints.update({key: EndpointResponseHook(key, normalizer) for key, normalizer in endpoint_hooks.items()})
        revision = hashlib.sha256((base.revision + provider_revision + endpoint_revision).encode()).hexdigest()
        return cls(providers, endpoints, revision)

    def bind(self, *, endpoint_id: str, provider_id: str) -> BoundResponseHooks:
        provider = self.hooks.get(str(provider_id).strip().lower())
        endpoint = self.endpoint_hooks.get(str(endpoint_id))
        return BoundResponseHooks(
            provider.normalize_updates if provider is not None else None,
            endpoint.normalize_updates if endpoint is not None else None,
            str(provider_id).strip().lower(), str(endpoint_id),
            provider.native_assembly if provider is not None and endpoint is None else None,
            provider.native_shapes if provider is not None and endpoint is None else frozenset(),
            bool(provider is not None and endpoint is None and provider.native_omits_unsigned_reasoning),
            bool(provider is not None and endpoint is None and provider.native_private_recovery_replay),
        )

    def normalize(
        self, *, endpoint_id: str, provider_id: str, model_id: str,
        wire_shape: WireShape, request: LLMRequestIR, updates: Iterable[LLMResponseUpdate],
    ) -> Iterator[LLMResponseUpdate]:
        """Explicit convenience conversion for semantic fixtures and callers.

        Runtime invocation and continuation never re-enter this facade: the
        invoker contract already guarantees adapted, validated semantic IR.
        """
        bound = self.bind(endpoint_id=endpoint_id, provider_id=provider_id)
        if bound.native_assembly is not None and bound.provider is None:
            raise ProviderResponseHookError("native-only response hook cannot run a portable response program")
        if bound.provider is None and bound.endpoint is None:
            yield from updates
            return
        context = ProviderResponseHookContext(endpoint_id, provider_id, model_id, wire_shape, request)
        yield from decode_response_blocks(bound.normalize_blocks(context, updates_to_blocks(updates)))


def _load_hook_files(
    root: Path, identity_key: str, *, provider: bool = False,
) -> tuple[dict[str, ResponseNormalizer], str]:
    loaded: dict[str, ResponseNormalizer] = {}
    digest = hashlib.sha256()
    if not root.is_dir():
        return loaded, digest.hexdigest()
    for path in sorted(root.rglob("*.py")):
        if path.name.startswith("_"):
            continue
        spec = importlib.util.spec_from_file_location(
            f"pal_response_hook_{identity_key}_{abs(hash(path.resolve()))}", path,
        )
        if spec is None or spec.loader is None:
            raise ProviderResponseHookError(f"cannot load response hook: {path}")
        module = importlib.util.module_from_spec(spec)
        try:
            # Reload edits even if size and filesystem timestamp match cached bytecode.
            source = path.read_bytes()
            exec(compile(source, str(path), "exec"), module.__dict__)
            digest.update(str(path.relative_to(root)).encode())
            digest.update(source)
        except Exception as exc:
            raise ProviderResponseHookError(f"response hook import failed: {path}") from exc
        identity = str(module.__dict__.get(identity_key) or "").strip()
        if provider:
            identity = identity.lower()
        normalizer = module.__dict__.get("normalize_blocks")
        if not identity or not callable(normalizer):
            raise ProviderResponseHookError(
                f"response hook must export {identity_key} and normalize_blocks: {path}"
            )
        if identity in loaded:
            raise ProviderResponseHookError(f"duplicate response hook for {identity}: {path}")
        loaded[identity] = normalizer
    return loaded, digest.hexdigest()
