"""Mount real builtin plugin capability providers on the native Portal tool facet.

The native resident owns the frozen tool surface, discovery and dispatch in
C++. This adapter compiles a builtin plugin's capability provider with the
compilers the legacy runtime uses and projects each compiled record onto the
language-neutral facet contract in ``pal.execution.native_tool_facet``.

It never constructs MainContext or LLMRuntime. A provider that needs them is
refused when it is mounted and nothing is registered: a non-singleton
target, an MCP contract, or an effect the facet cannot settle (external
I/O or control). Two more mount only as the provider module says so: a
coroutine handler, which runs on the facet's own loop, and a write without
idempotency, which needs a custody factory for its alias.

A provider module may name the actions it publishes (``actions``). Each
named action must exist and be mountable; the others are not mounted. The
selection is a declared surface difference, written in the provider module,
never a silent drop of whatever the facet happened to refuse.
"""
from __future__ import annotations

from collections.abc import Callable, Iterable, Mapping
import inspect
from types import CoroutineType
from typing import Any

from pal.execution.capability_compiler import compile_provider_subtree, declared_asynchronous_aliases
from pal.execution.contracts import CapabilityCall, CapabilityResult
from pal.execution.native_tool_facet import (
    FacetDeliveryHandle,
    FacetToolContext,
    FacetToolDescriptor,
    FacetToolHandler,
    FacetToolOutcome,
    FacetToolSession,
    mount_callable_tools,
)
from pal.execution.tool_facade import (
    EffectKind,
    Idempotency,
    dump_input,
    render_invalid_arguments,
)
from pal.execution.tool_registry import (
    CompiledToolRecord,
    ToolRegistryGeneration,
    compile_registry_generation,
)
from pal.shared import RuntimeStatus
from pal.shared.capability_forest import SINGLETON_TARGET
from pydantic import ValidationError


FacetRegister = Callable[[FacetToolDescriptor, FacetToolHandler], None]


def _strand(coroutine: CoroutineType[Any, Any, CapabilityResult]) -> None:
    """Close a handler's coroutine the facet will not run, and the one it holds.

    The compiler's wrapper keeps the handler's own awaitable in its frame
    until it is awaited; closing only the wrapper would leave that one
    unawaited.
    """
    frame = coroutine.cr_frame
    for value in (frame.f_locals.values() if frame is not None else ()):
        if inspect.iscoroutine(value):
            value.close()
    coroutine.close()
# What a tool's delivery is, once its result exists: None when there is nothing to settle.
FacetCustodyFactory = Callable[[CapabilityResult], FacetDeliveryHandle | None]

# Effects the native facet settles itself: no approval owner and no delivery
# custody is needed beyond the resident's own result commit.
_SETTLEABLE_EFFECTS = frozenset({EffectKind.NONE, EffectKind.LOCAL_READ, EffectKind.LOCAL_WRITE})
# Discovery facts the legacy search records publish for every alias.
_SEARCH_TAG_KEYS = ("tags", "family", "module_id", "search_objects", "search_terms", "search_auxiliary_terms", "search_intents")


class NativeToolMountError(ValueError):
    """A builtin plugin provider cannot be mounted on the native tool facet."""


def _refuse_unsettled(record: CompiledToolRecord, *, custody: bool = False) -> None:
    execution = record.execution
    if execution.effect_kind not in _SETTLEABLE_EFFECTS:
        raise NativeToolMountError(f"{record.alias}: effect {execution.effect_kind.value} has no native facet settlement owner")
    if execution.effect_kind is EffectKind.LOCAL_WRITE and execution.idempotency is not Idempotency.IDEMPOTENT and not custody:
        raise NativeToolMountError(f"{record.alias}: a non-idempotent local write needs delivery custody")
    if record.is_mcp or record.input_model is None:
        raise NativeToolMountError(f"{record.alias}: only internal typed tool contracts are mountable")


def _facet_handler(
    record: CompiledToolRecord, generation: ToolRegistryGeneration, custody: FacetCustodyFactory | None = None,
) -> FacetToolHandler:
    input_model = record.input_model
    if input_model is None:
        raise NativeToolMountError(f"{record.alias}: only internal typed tool contracts are mountable")
    binding = record.binding

    def handler(args: dict[str, Any], ctx: dict[str, Any]) -> FacetToolOutcome:
        try:
            validated = input_model.model_validate(dict(args or {}), strict=True)
        except (ValidationError, TypeError) as exc:
            # Same rejection text the legacy runtime returns for bad arguments.
            error = render_invalid_arguments(record.alias, exc, record.input_schema)
            return FacetToolOutcome(
                ok=False, status="error", content=error,
                structured={"error": {"code": "invalid_arguments", "retry": "correct_input"}},
            )
        call = CapabilityCall(
            name=record.canonical_path,
            args=dump_input(validated),
            meta={"turn_id": str(ctx.get("turn_id") or ""), "call_id": str(ctx.get("call_id") or "")},
        )
        result = binding.callable(call)
        if inspect.isawaitable(result):
            run_async = ctx.get("run_async")
            if not inspect.iscoroutine(result) or not callable(run_async):
                if inspect.iscoroutine(result):
                    _strand(result)
                return FacetToolOutcome(
                    ok=False, status="error", content=f"tool requires asynchronous execution: {record.alias}",
                    structured={"error": {"code": "async_required", "retry": "do_not_retry"}},
                )
            # A coroutine handler runs on the facet's own loop; this lane waits for its answer.
            result = run_async(result)
        if not isinstance(result, CapabilityResult):
            return FacetToolOutcome(
                ok=False, status="error", content=f"tool returned an untyped result: {record.alias}",
                structured={"error": {"code": "handler_error", "retry": "reconcile_first"}},
            )
        delivery = custody(result) if custody is not None else None
        if delivery is not None and (delivery.commit is None or delivery.abort is None):
            return FacetToolOutcome(
                ok=False, status="error", content=f"tool declared a delivery without commit and abort: {record.alias}",
                structured={"error": {"code": "handler_error", "retry": "reconcile_first"}},
            )
        ok = result.status == RuntimeStatus.OK
        text = generation.project_llm_text(result.llm_text)
        if not ok and result.recovery_hint and result.recovery_hint not in text:
            text = f"{text}\n{result.recovery_hint}"
        return FacetToolOutcome(
            ok=ok, status=str(result.status), content=text,
            structured=result.structured, provider_id=record.source,
            # Reference material the tool declared for the user's side: the kernel delivers it after the batch.
            contexts=tuple(FacetToolContext(
                content=message.content, semantic_kind=message.semantic_kind, metadata=dict(message.metadata), artifact_ids=tuple(message.artifact_ids),
            ) for message in result.context_messages),
            delivery=delivery,
        )

    return handler


def mount_native_tool_provider(
    register: FacetRegister,
    provider: Any,
    *,
    module_id: str,
    lifecycle_scope: str,
    detachable: bool,
    actions: Iterable[str] | None = None,
    run_coroutines: bool = False,
    custody: Mapping[str, FacetCustodyFactory] | None = None,
) -> FacetToolSession:
    """Mount the admitted actions of ``provider`` and return its facet session.

    The session carries the teardown callback and the legacy search records
    of the mounted tools, so the resident can rank them with the same facts
    the legacy runtime compiles.

    Without ``actions`` every action of the provider must be mountable. With
    ``actions`` the provider module names the aliases it publishes; each must
    exist and be mountable, and nothing else is mounted. A coroutine action
    mounts only with ``run_coroutines``: its handler then runs on the facet's
    own loop. An action that writes without idempotency mounts only with a
    custody factory for its alias: what to commit once its result is in the
    conversation, and what to undo when it is not.
    """
    declared = declared_asynchronous_aliases(provider)
    custody = dict(custody or {})
    unknown_custody = sorted(set(custody) - {alias for alias in (actions or ())})
    if unknown_custody:
        raise NativeToolMountError(f"{module_id}: custody named for actions it does not publish: {', '.join(unknown_custody)}")
    if actions is None and declared and not run_coroutines:
        raise NativeToolMountError(
            f"{module_id}: asynchronous actions are not mountable: {', '.join(sorted(declared))}",
        )
    subtree = compile_provider_subtree(
        provider, module_id=module_id, lifecycle_scope=lifecycle_scope, detachable=detachable,
    )
    if any(node.target_id != SINGLETON_TARGET for node in subtree.nodes):
        raise NativeToolMountError(f"{module_id}: targeted capabilities are not mountable")
    generation = compile_registry_generation(generation_id=1, mounted_subtrees={module_id: subtree})
    records = {**generation.direct_aliases, **generation.indirect_aliases}
    if actions is None:
        selected = sorted(records)
    else:
        selected = sorted(dict.fromkeys(actions))
        unknown = [alias for alias in selected if alias not in records]
        if unknown:
            raise NativeToolMountError(f"{module_id}: declares no tool actions {', '.join(unknown)}")
    specs: list[tuple[FacetToolDescriptor, FacetToolHandler]] = []
    for alias in selected:
        record = records[alias]
        if alias in declared and not run_coroutines:
            raise NativeToolMountError(f"{module_id}: asynchronous actions are not mountable: {alias}")
        _refuse_unsettled(record, custody=alias in custody)
        search = generation.search_records[alias]
        tags: list[str] = []
        for key in _SEARCH_TAG_KEYS:
            value = search[key]
            tags.extend(str(item) for item in (value if isinstance(value, (list, tuple)) else (value,)))
        specs.append((
            FacetToolDescriptor(
                alias=record.alias,
                canonical=record.canonical_path,
                description=record.compiled_description,
                input_schema=dict(record.input_schema),
                mode=record.execution.invocation_mode.value,
                domain=str(search["domain"]),
                summary=record.guidance.purpose,
                tags=tuple(dict.fromkeys(item for item in tags if item)),
                provider_id=record.source,
            ),
            _facet_handler(record, generation, custody.get(alias)),
        ))
    if not specs:
        raise NativeToolMountError(f"{module_id}: declares no mountable tool actions")
    mount_callable_tools(register, specs)
    subtree.mounted = True

    def unmount() -> None:
        subtree.admission.live = False
        subtree.mounted = False

    return FacetToolSession(close=unmount, search_records={alias: generation.search_records[alias] for alias in selected})
