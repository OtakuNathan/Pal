"""Trusted capability and mode selection, independent of mutable cache history."""
from __future__ import annotations

from dataclasses import dataclass, replace
from enum import StrEnum
import math
from types import MappingProxyType
from typing import Any, Literal, Mapping, TYPE_CHECKING
from pal.llm.cache_capabilities import CacheProfileError, PromptCacheDialect, explicit_lookup_limit
from pal.llm.ir import WireShape
from pal.llm.cache_tail import POLICY
from pal.llm.shapes.base import ShapeContext

if TYPE_CHECKING:
    from pal.llm.native_model_service import NativeBindingPolicy

@dataclass(frozen=True)
class CacheProfile:
    """Narrow, immutable cache strategy selection for one provider family.

    Selection only: a profile chooses a dialect and wire flags. It owns no
    cache state, no secrets, and no planner internals. Unconfigured endpoints
    use implicit caching. Legacy names select the new strategies.
    """

    profile_id: str
    strategy: str
    dialect: PromptCacheDialect
    allow_explicit_breakpoints: bool = True
    allow_stable_anchor_marker: bool = False
    stable_prompt_cache_key: bool = True
    stable_session_id: bool = True
    telemetry_usage_required: bool = True
    version: str = "3"


# Legacy configuration aliases. Protocol binding comes from the endpoint,
# independently of the historical provider-specific profile name.
CACHE_PROFILES: Mapping[str, CacheProfile] = MappingProxyType({
    "openai_explicit_economic_v1": CacheProfile("openai_explicit_economic_v1", POLICY,
        PromptCacheDialect.OPENAI_RESPONSES_EXPLICIT, version="3"),
    "openrouter_astra_legacy_explicit": CacheProfile(
        profile_id="openrouter_astra_legacy_explicit",
        strategy=POLICY,
        dialect=PromptCacheDialect.OPENROUTER_OPENAI_EXPLICIT,
    ),
    "openrouter_astra_provider_implicit": CacheProfile(
        profile_id="openrouter_astra_provider_implicit",
        strategy="provider_implicit",
        dialect=PromptCacheDialect.OPENROUTER_AUTOMATIC,
        allow_explicit_breakpoints=False,
    ),
    "openrouter_astra_hybrid_anchor": CacheProfile(
        profile_id="openrouter_astra_hybrid_anchor",
        strategy="fixed_anchors",
        dialect=PromptCacheDialect.OPENROUTER_AUTOMATIC,
        allow_explicit_breakpoints=False,
        allow_stable_anchor_marker=True,
    ),
})


def cache_options(context: ShapeContext) -> Mapping[str, Any]:
    options = context.capabilities.get("prompt_cache", {}) or {}
    if not isinstance(options, Mapping):
        raise CacheProfileError("prompt_cache must be an object")
    return options


def native_dialect(context: ShapeContext) -> PromptCacheDialect:
    return context.cache_capabilities.explicit_dialect


def available_modes(context: ShapeContext) -> tuple[str, ...]:
    dialect = native_dialect(context)
    if dialect in OPENAI_EXPLICIT:
        return ("implicit", "hybrid", "explicit")
    if dialect in ANTHROPIC_EXPLICIT:
        return ("implicit", "explicit")
    return ("implicit",)


OPENAI_EXPLICIT = frozenset((PromptCacheDialect.OPENAI_RESPONSES_EXPLICIT,
    PromptCacheDialect.OPENAI_CHAT_EXPLICIT, PromptCacheDialect.OPENROUTER_OPENAI_EXPLICIT))
ANTHROPIC_EXPLICIT = frozenset((PromptCacheDialect.ANTHROPIC_EXPLICIT,
    PromptCacheDialect.OPENROUTER_ANTHROPIC_EXPLICIT))


def resolve_profile(context: ShapeContext) -> CacheProfile | None:
    options = cache_options(context)
    if options.get("enabled") is False or "mode" in options:
        return None
    name = str(options.get("cache_profile") or "").strip()
    if not name:
        return None
    if name not in CACHE_PROFILES:
        raise CacheProfileError(f"unknown cache_profile: {name}")
    profile = CACHE_PROFILES[name]
    if native_dialect(context) not in OPENAI_EXPLICIT:
        raise CacheProfileError(f"cache_profile {name} requires a supported OpenAI cache endpoint")
    requested = options.get("dialect")
    if requested and requested not in (profile.dialect.value, native_dialect(context).value):
        raise CacheProfileError("cache_profile conflicts with explicit dialect")
    return profile


def resolve_mode(context: ShapeContext) -> str:
    options = cache_options(context)
    if options.get("enabled") is False:
        return "disabled"
    if "mode" in options:
        mode = str(options["mode"])
    else:
        profile = resolve_profile(context)
        if profile:
            mode = ("hybrid" if profile.allow_stable_anchor_marker else
                    "explicit" if profile.allow_explicit_breakpoints else "implicit")
        elif options.get("dialect"):
            try:
                dialect = PromptCacheDialect(options["dialect"])
            except ValueError as exc:
                raise CacheProfileError(f"unknown cache dialect: {options['dialect']}") from exc
            if dialect == PromptCacheDialect.NONE:
                return "disabled"
            mode = "explicit" if dialect in OPENAI_EXPLICIT | ANTHROPIC_EXPLICIT else "implicit"
            if mode == "explicit" and dialect != native_dialect(context):
                raise CacheProfileError("cache dialect does not match endpoint protocol")
        else:
            mode = "implicit"
    if mode not in available_modes(context):
        raise CacheProfileError(f"cache mode {mode!r} unavailable; supported: {', '.join(available_modes(context))}")
    return mode


def resolve_dialect(context: ShapeContext) -> PromptCacheDialect:
    mode = resolve_mode(context)
    if mode == "disabled":
        return PromptCacheDialect.NONE
    if mode in ("explicit", "hybrid"):
        return native_dialect(context)
    # Implicit means no local caching controls, including Anthropic auto opt-in.
    return context.cache_capabilities.implicit_dialect


def validate_cache_policy(context: ShapeContext) -> None:
    resolve_dialect(context)


class CacheAffinityKind(StrEnum):
    NONE = "none"
    KEY = "key"
    SESSION = "session"
    KEY_SESSION = "key_session"


@dataclass(frozen=True, slots=True)
class NativeCacheAffinity:
    """Cold shape binding for an automatic cache policy, never a marker plan."""
    kind: CacheAffinityKind = CacheAffinityKind.NONE
    profile: str = ""

    @property
    def identity(self) -> tuple[str, str]:
        return self.kind.value, self.profile


def request_cache_context(context: ShapeContext, metadata: Mapping[str, Any]) -> ShapeContext:
    selection = metadata.get("cache_policy_selection")
    if selection is None:
        snapshot = metadata.get("cache_policy_snapshot")
        if isinstance(snapshot, Mapping):
            endpoint = snapshot.get(context.endpoint_id)
            if isinstance(endpoint, Mapping):
                selection = endpoint.get("policy")
    if selection is None:
        return context
    if not isinstance(selection, Mapping):
        raise CacheProfileError("cache policy selection must be an object")
    return replace(context, capabilities={**context.capabilities, "prompt_cache": selection})


def native_cache_affinity(context: ShapeContext, *, automatic: bool) -> NativeCacheAffinity | None:
    mode = resolve_mode(context)
    dialect = resolve_dialect(context)
    if mode == "disabled" or (mode == "implicit" and dialect is PromptCacheDialect.NONE):
        return NativeCacheAffinity()
    if not automatic or mode != "implicit":
        return None
    if dialect is PromptCacheDialect.OPENROUTER_ANTHROPIC_AUTOMATIC:
        return NativeCacheAffinity()
    if dialect not in {PromptCacheDialect.OPENAI_AUTOMATIC, PromptCacheDialect.OPENROUTER_AUTOMATIC}:
        return None
    profile = cache_options(context).get("cache_profile") or ""
    if not isinstance(profile, str):
        return None
    if dialect is PromptCacheDialect.OPENAI_AUTOMATIC:
        return NativeCacheAffinity(CacheAffinityKind.KEY, profile)
    return NativeCacheAffinity(CacheAffinityKind.KEY_SESSION if resolve_profile(context) else CacheAffinityKind.SESSION, profile)


@dataclass(frozen=True, slots=True)
class NativeAnthropicPolicy:
    """Cold bound economics, never a Python moving cache ledger."""
    gateway: bool
    minimum: int
    threshold: int
    read: float
    anchor_write: float
    frontier_write: float
    affinity: NativeCacheAffinity
    generation: str

    @property
    def identity(self) -> tuple[str, ...]:
        return (*self.affinity.identity, "anthropic-economic", self.generation, str(self.minimum), str(self.threshold),
                str(self.read), str(self.anchor_write), str(self.frontier_write))

    def wire(self) -> dict[str, Any]:
        return {"gateway": self.gateway, "minimum": self.minimum, "threshold": self.threshold,
                "read": self.read, "anchor_write": self.anchor_write, "frontier_write": self.frontier_write}


def native_anthropic_policy(context: ShapeContext, *, minimum: int = 1024, threshold: int = 1024) -> NativeAnthropicPolicy | None:
    dialect = resolve_dialect(context)
    if (context.wire_shape is not WireShape.ANTHROPIC_MESSAGES or resolve_mode(context) != "explicit"
            or dialect not in (PromptCacheDialect.ANTHROPIC_EXPLICIT, PromptCacheDialect.OPENROUTER_ANTHROPIC_EXPLICIT)):
        return None
    options = cache_options(context)
    profile = options.get("cache_profile") or ""
    if not isinstance(profile, str):
        return None

    def integer(key: str, default: int) -> int:
        try:
            return max(0, int(options[key])) if options.get(key) is not None else int(default)
        except (TypeError, ValueError):
            return int(default)

    def real(key: str, default: float) -> float:
        try:
            return max(0., float(options[key])) if options.get(key) is not None else float(default)
        except (TypeError, ValueError):
            return float(default)

    minimum, threshold = integer("minimum_tokens", minimum), integer("net_threshold_tokens", threshold)
    read, anchor, frontier = real("read_multiplier", .1), real("anchor_write_multiplier", 2.), real("frontier_write_multiplier", real("write_multiplier", 1.25))
    if not (0 <= minimum < 2**64 and 0 <= threshold < 2**64 and all(math.isfinite(n) and n >= 0 for n in (read, anchor, frontier))):
        raise CacheProfileError("unrepresentable native Anthropic economics")
    gateway = dialect is PromptCacheDialect.OPENROUTER_ANTHROPIC_EXPLICIT
    return NativeAnthropicPolicy(gateway, minimum, threshold, read, anchor, frontier,
        NativeCacheAffinity(CacheAffinityKind.SESSION if gateway else CacheAffinityKind.NONE, profile),
        str(options.get("generation") or "0"))


@dataclass(frozen=True, slots=True)
class NativeGenerationMarkerPolicy:
    """A bound shape's immutable cache controls, independent of request content."""
    mode: Literal["explicit", "hybrid"]
    gateway: bool
    lookup_limit: int
    affinity: NativeCacheAffinity
    wire_shape: WireShape

    @property
    def identity(self) -> tuple[str, ...]:
        return (*self.affinity.identity, self.mode, "gateway" if self.gateway else "direct", str(self.lookup_limit))


def native_generation_marker_policy(context: ShapeContext) -> NativeGenerationMarkerPolicy | None:
    direct = {WireShape.OPENAI_RESPONSE: PromptCacheDialect.OPENAI_RESPONSES_EXPLICIT,
              WireShape.OPENAI_COMPLETION: PromptCacheDialect.OPENAI_CHAT_EXPLICIT}.get(context.wire_shape)
    if direct is None:
        return None
    mode = resolve_mode(context)
    dialect = resolve_dialect(context)
    if mode not in ("explicit", "hybrid") or dialect not in (direct, PromptCacheDialect.OPENROUTER_OPENAI_EXPLICIT):
        return None
    profile = cache_options(context).get("cache_profile") or ""
    if not isinstance(profile, str):
        return None
    gateway = dialect is PromptCacheDialect.OPENROUTER_OPENAI_EXPLICIT
    affinity = NativeCacheAffinity(CacheAffinityKind.KEY_SESSION if gateway else CacheAffinityKind.KEY, profile)
    return NativeGenerationMarkerPolicy("explicit" if mode == "explicit" else "hybrid", gateway,
                                        explicit_lookup_limit(context) if mode == "explicit" else 2, affinity, context.wire_shape)


def native_response_marker_policy(context: ShapeContext) -> NativeGenerationMarkerPolicy | None:
    return native_generation_marker_policy(context) if context.wire_shape is WireShape.OPENAI_RESPONSE else None


def native_completion_marker_policy(context: ShapeContext) -> NativeGenerationMarkerPolicy | None:
    return native_generation_marker_policy(context) if context.wire_shape is WireShape.OPENAI_COMPLETION else None

def binding_affinity(policy: NativeBindingPolicy) -> NativeCacheAffinity:
    return NativeCacheAffinity(CacheAffinityKind(policy.affinity),policy.affinity_profile)


def binding_marker(policy: NativeBindingPolicy, shape: WireShape) -> NativeGenerationMarkerPolicy | None:
    if policy.marker is None:
        return None
    gateway,limit=policy.marker
    if policy.mode not in ("explicit","hybrid"):
        raise CacheProfileError("native marker binding has invalid mode")
    return NativeGenerationMarkerPolicy(policy.mode,gateway,limit,binding_affinity(policy),shape)


def binding_economic(policy: NativeBindingPolicy) -> NativeAnthropicPolicy | None:
    if policy.economic is None:
        return None
    gateway,minimum,threshold,read,anchor,frontier,generation=policy.economic
    return NativeAnthropicPolicy(gateway,minimum,threshold,read,anchor,frontier,binding_affinity(policy),generation)
