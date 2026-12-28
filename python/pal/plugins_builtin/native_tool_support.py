"""Mount real builtin plugin capability providers on the native Portal tool facet.

The native resident owns the frozen tool surface, discovery and dispatch in
C++. This adapter compiles a builtin plugin's capability provider with the
compilers the legacy runtime uses and projects each compiled record onto the
language-neutral facet contract in ``pal.execution.native_tool_facet``.

It never constructs MainContext or LLMRuntime. A provider that needs them is
refused when it is mounted and nothing is registered: a non-singleton
target, an MCP contract (projected separately by the MCP plugin), or an effect the facet cannot settle. Two mount
only as the provider module says so: a coroutine handler, which runs on the
facet's own loop, and an effect without idempotency, local or external,
which needs a custody factory for its alias.

What a handler returned is settled as the legacy runtime settles it, by the
record's own rules and output contract: the rules choose the route, the
effect and the retry from what came back, and the contract whether the
output may stand.

A provider module may name the actions it publishes (``actions``). Each
named action must exist and be mountable; the others are not mounted. The
selection is a declared surface difference, written in the provider module,
never a silent drop of whatever the facet happened to refuse.
"""
from __future__ import annotations

from collections.abc import Callable, Iterable, Mapping
from dataclasses import dataclass, field
import inspect
from collections.abc import Awaitable
from typing import Any

from pal.execution.capability_compiler import compile_provider_subtree, declared_asynchronous_aliases
from pal.execution.contracts import CapabilityCall, CapabilityResult
from pal.execution.native_tool_facet import (
    FacetDeliveryHandle,
    FacetReceipt,
    FacetToolContext,
    FacetToolDescriptor,
    FacetToolHandler,
    FacetToolOutcome,
    FacetToolSession,
    mount_callable_tools,
)
from pal.execution.result_guidance import resolve_failure_guidance
from pal.execution.result_rules import ResultFacts, ResultRoute, ResultSource
from pal.execution.tool_facade import (
    EffectKind,
    EffectReceipt,
    Idempotency,
    ToolExecutionError,
    ToolRejectedError,
    dump_input,
    dump_output,
    render_invalid_arguments,
    validate_output,
)
from pal.execution.tool_registry import (
    CompiledToolRecord,
    ToolRegistryGeneration,
    compile_registry_generation,
)
from pal.shared import RuntimeStatus
from pal.shared.capability_forest import SINGLETON_TARGET
from pal.shared.diagnostics import exception_report
from pal.shared.result_rendering import render_structured_for_llm
from pal.shared.tool_protocol import EffectOutcome, RetryDirective, ToolAffordance
from pydantic import ValidationError


FacetRegister = Callable[[FacetToolDescriptor, FacetToolHandler], None]


# What a tool's delivery is, once its result exists: None when there is nothing to settle.
FacetCustodyFactory = Callable[[CapabilityResult], FacetDeliveryHandle | None]


@dataclass(frozen=True)
class _Settled:
    ok: bool
    status: str
    content: str
    structured: dict[str, Any] | None
    receipt: FacetReceipt
    affordances: tuple[ToolAffordance, ...] = ()
    model_metadata: dict[str, Any] = field(default_factory=dict)


def _edit_facts(fields: Mapping[str, Any]) -> dict[str, Any]:
    return {key: fields[key] for key in ("applied_edit_indices", "failed_edits") if key in fields}


def _result_metadata(result: CapabilityResult, structured: dict[str, Any] | None, hint: str) -> dict[str, Any]:
    fields = structured or {}
    meta: dict[str, Any] = {}
    if result.status != RuntimeStatus.OK:
        raw_error = fields.get("error")
        if isinstance(raw_error, dict):
            raw_error = raw_error.get("message") or raw_error.get("reason")
        code = fields.get("error_code")
        if isinstance(code, str) and code:
            meta["code"] = code
        else:
            reason_code = fields.get("reason")
            if isinstance(reason_code, str) and reason_code.isascii() and reason_code.replace("_", "").isalnum():
                meta["code"] = reason_code
        reason = result.public_error or fields.get("cleanup_error") or raw_error
        if not reason and fields.get("timed_out"):
            reason = f"Command timed out after {fields['timeout_ms']} ms." if fields.get("timeout_ms") else "Command timed out."
        if not reason and fields.get("cancelled"):
            reason = "Command was cancelled."
        if not reason:
            reason = result.text
        if isinstance(reason, str) and reason:
            # A shell result may duplicate all of stdout/stderr in result.text.
            # Keep the owner-authored summary separately, not that bulk output.
            meta["error"] = (reason.split("\n", 1)[0]
                             if reason == result.text == result.llm_text and not result.public_error
                             else reason)
        if result.public_returncode is not None:
            meta["returncode"] = result.public_returncode
        for key in ("timeout_ms", "termination_signal"):
            if fields.get(key) and (fields.get("timed_out") or fields.get("cancelled")):
                meta.setdefault("details", {})[key] = fields[key]
    if hint:
        meta["recovery"] = hint
    if fields.get("failed_edits"):
        # Partial edits are an applied effect, not a failed whole request.
        meta.setdefault("details", {})["failed_edits"] = fields["failed_edits"]
    return meta


def _settle(record: CompiledToolRecord, generation: ToolRegistryGeneration, result: CapabilityResult,
            *, external_output: tuple[Any, Callable[[Any], None]] | None = None) -> _Settled:
    """What the legacy runtime makes of a handler's result.

    The record's result rules choose the route, the effect and the retry from
    what came back; its output contract chooses whether the output may stand.
    A failure keeps the handler's public cause and occurrence-specific recovery.
    """
    structured = result.structured if isinstance(result.structured, dict) else None
    unvalidated = {"output": structured if structured is not None else {"text": result.text}, "llm_text": str(result.llm_text or "")}
    receipt = result.effect_receipt.outcome if isinstance(result.effect_receipt, EffectReceipt) else None
    text = generation.project_llm_text(str(result.llm_text or ""))
    rules = generation.result_rules
    if result.status != RuntimeStatus.OK:
        hint, affordances = resolve_failure_guidance(
            handler_recovery_hint=str(result.recovery_hint or ""), handler_affordances=tuple(result.affordances or ()),
        )
        declared = (structured or {}).get("retry")
        plan = rules.decide(record.execution, record.requires_effect_receipt, ResultFacts(
            ResultSource.OWNER_FAILURE, receipt, (structured or {}).get("kind") == "rejected",
            RetryDirective(declared) if isinstance(declared, str) and declared in {item.value for item in RetryDirective} else None,
        ))
        if plan.route not in {ResultRoute.REJECTED, ResultRoute.FAILED}:
            raise RuntimeError("invalid owner failure result plan")
        if not text.strip():
            text = str(result.text or "")
        if hint and hint not in text:
            text = f"{text}\n{hint}"
        rejected = plan.route is ResultRoute.REJECTED
        return _Settled(False, "rejected" if rejected else "error", text, structured,
                        FacetReceipt("rejected" if rejected else "failed", plan.effect, plan.failure_retry),
                        tuple(affordances), _result_metadata(result, structured, hint))
    plan = rules.decide(record.execution, record.requires_effect_receipt, ResultFacts(ResultSource.RETURNED, receipt))
    failure = {"error": {"retry": plan.failure_retry.value, "effect": plan.effect.value}}
    if plan.route is ResultRoute.MISSING_RECEIPT:
        message = f"Effect outcome is unknown for {record.alias}; the handler returned no effect receipt."
        return _Settled(False, "error", (
            f"{message} Reconcile before retrying.\n"
            "Unvalidated tool result:\n" + render_structured_for_llm(unvalidated)
        ), {**failure, "error": {**failure["error"], "code": "missing_effect_receipt"}},
            FacetReceipt("failed", plan.effect, plan.failure_retry),
            model_metadata={"code": "missing_effect_receipt", "error": message, "recovery": "Reconcile before retrying."})
    if plan.route is not ResultRoute.VALIDATE:
        raise RuntimeError("invalid handler return result plan")
    try:
        if external_output is not None and record.is_mcp:
            output, validate_external = external_output
            unvalidated["output"] = output
            validate_external(output)
        else:
            if record.output_model is None:
                raise TypeError("internal tool has no OutputModel")
            output = dump_output(validate_output(record.output_model, unvalidated["output"]))
    except (ValidationError, TypeError) as exc:
        outcome = plan.validation_failure_effect
        detail = ({"fields": [{"field": ".".join(map(str, row["loc"])), "error": row["msg"]}
                             for row in exc.errors(include_url=False, include_context=False, include_input=False)]}
                  if isinstance(exc, ValidationError) else {})
        return _Settled(False, "error", (
            f"Tool output contract error for {record.alias}; effect={outcome.value}.\nValidation error:\n{exception_report(exc)}\n"
            "This is a tool/provider output error, not a task argument error. Inspect the captured result and repair the tool/provider "
            "contract; do not repeat side effects to retrieve this output.\nUnvalidated tool result:\n" + render_structured_for_llm(unvalidated)
        ), {"error": {"code": "output_validation_failed", "retry": plan.failure_retry.value, "effect": outcome.value}},
            FacetReceipt("failed", outcome, plan.failure_retry), model_metadata={
                "code": "output_validation_failed",
                "error": f"{record.alias} returned invalid output." if detail else str(exc),
                "recovery": "Do not repeat side effects to retrieve this output.",
                "details": detail,
            })
    return _Settled(True, str(result.status), text, output, FacetReceipt("complete", plan.effect),
                    tuple(result.affordances or ()), _result_metadata(result, structured, str(result.recovery_hint or "")))

# Effects the facet settles itself, by the record's result rules. A read, local or external, holds nothing.
# An effect without idempotency holds a delivery, whatever it touched: what to commit once its result is
# in the conversation, and what to undo when it is not. What cannot be undone says so: its custody is the
# retry the rules give it, reconcile before repeating, not a rollback.
_SETTLEABLE_EFFECTS = frozenset({EffectKind.NONE, EffectKind.LOCAL_READ, EffectKind.LOCAL_WRITE, EffectKind.EXTERNAL_READ, EffectKind.EXTERNAL_WRITE, EffectKind.CONTROL})
# Discovery facts the legacy search records publish for every alias.
_SEARCH_TAG_KEYS = ("tags", "family", "module_id", "search_objects", "search_terms", "search_auxiliary_terms", "search_intents")


class NativeToolMountError(ValueError):
    """A builtin plugin provider cannot be mounted on the native tool facet."""


def _refuse_unsettled(record: CompiledToolRecord, *, custody: bool = False) -> None:
    execution = record.execution
    if execution.effect_kind not in _SETTLEABLE_EFFECTS:
        raise NativeToolMountError(f"{record.alias}: effect {execution.effect_kind.value} has no native facet settlement owner")
    if execution.idempotency is not Idempotency.IDEMPOTENT and not custody:
        raise NativeToolMountError(f"{record.alias}: a non-idempotent {execution.effect_kind.value} needs delivery custody")
    if record.is_mcp or record.input_model is None:
        raise NativeToolMountError(f"{record.alias}: only internal typed tool contracts are mountable")


def _facet_handler(
    record: CompiledToolRecord, generation: ToolRegistryGeneration, custody: FacetCustodyFactory | None = None,
) -> FacetToolHandler:
    input_model = record.input_model
    if input_model is None:
        raise NativeToolMountError(f"{record.alias}: only internal typed tool contracts are mountable")
    binding = record.binding

    def handler(args: dict[str, Any], ctx: dict[str, Any]) -> FacetToolOutcome | Awaitable[FacetToolOutcome]:
        try:
            validated = input_model.model_validate(dict(args or {}), strict=True)
        except (ValidationError, TypeError) as exc:
            # Same rejection text the legacy runtime returns for bad arguments.
            error = render_invalid_arguments(record.alias, exc, record.input_schema)
            return FacetToolOutcome(
                ok=False, status="error", content=error,
                structured={"error": {"code": "invalid_arguments", "retry": "correct_input"}},
                receipt=FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.CORRECT_INPUT),
                model_metadata={"code": "invalid_arguments", "error": error,
                                "recovery": "Correct the reported fields using the accepted arguments before retrying."},
            )
        meta: dict[str, Any] = {"turn_id": str(ctx.get("turn_id") or ""), "call_id": str(ctx.get("call_id") or "")}
        if "source_window" in ctx and record.module_id == "execution" and record.alias == "read_file":
            batch, index, hints = ctx["source_window"]
            validated_hints = []
            for hint in hints:
                try:
                    candidate = dump_input(input_model.model_validate(hint, strict=True))
                except (ValidationError, TypeError):
                    break  # The actual invocation owns rejection and diagnostics.
                target = candidate.get("target", 0)
                if type(target) is not int or target != 0:
                    break
                validated_hints.append({k: v for k, v in candidate.items() if k != "target"})
            meta["source_window"] = (batch, index, validated_hints)
        call = CapabilityCall(name=record.canonical_path, args=dump_input(validated), meta=meta)
        try:
            result = binding.async_callable(call) if binding.async_callable is not None else binding.callable(call)
            if inspect.isawaitable(result):
                return finish(result)
            return project(result)
        except (ToolRejectedError, ToolExecutionError) as exc:
            return failed(exc)

    async def finish(pending: Awaitable[CapabilityResult]) -> FacetToolOutcome:
        try:
            result = await pending
        except (ToolRejectedError, ToolExecutionError) as exc:
            return failed(exc)
        return project(result)

    def failed(exc: ToolRejectedError | ToolExecutionError) -> FacetToolOutcome:
        hint, affordances = resolve_failure_guidance(
            handler_recovery_hint=exc.recovery_hint,
            handler_affordances=list(exc.affordances),
        )
        if isinstance(exc, ToolExecutionError):
            owner = exc.effect_receipt
            plan = generation.result_rules.decide(record.execution, record.requires_effect_receipt, ResultFacts(
                ResultSource.HANDLER_ERROR, owner.outcome if isinstance(owner, EffectReceipt) else None,
                explicit_retry=exc.retry if isinstance(exc.retry, RetryDirective) else None,
            ))
            if plan.route is not ResultRoute.FAILED:
                raise RuntimeError("invalid handler error result plan")
            retry = plan.failure_retry
            receipt = FacetReceipt("failed", plan.effect, retry)
            structured: dict[str, Any] = {"details": dict(exc.details)}
            text = f"{record.alias}: {exc.public_reason}"
            status = "error"
        else:
            retry = exc.retry
            receipt = FacetReceipt("rejected", EffectOutcome.NOT_STARTED, retry)
            structured = dict(exc.details)
            text = str(exc)
            status = "rejected"
        if hint:
            structured["recovery"] = hint
            if hint not in text:
                text = f"{text}\n{hint}"
        structured["error"] = {
            "code": exc.error_code, "retry": retry.value, "effect": receipt.effect.value,
        }
        return FacetToolOutcome(
            ok=False, status=status, content=text, structured=structured, provider_id=record.source, receipt=receipt,
            affordances=tuple(affordances), model_metadata={
                "code": exc.error_code, "error": exc.public_reason, "recovery": hint,
                "details": _edit_facts(exc.details),
            },
        )

    def project(result: CapabilityResult) -> FacetToolOutcome:
        if not isinstance(result, CapabilityResult):
            return FacetToolOutcome(
                ok=False, status="error", content=f"tool returned an untyped result: {record.alias}",
                structured={"error": {"code": "handler_error", "retry": "reconcile_first"}},
                receipt=FacetReceipt("failed", EffectOutcome.UNKNOWN, RetryDirective.RECONCILE_FIRST),
            )
        delivery = custody(result) if custody is not None else None
        if delivery is not None and (delivery.commit is None or delivery.abort is None):
            return FacetToolOutcome(
                ok=False, status="error", content=f"tool declared a delivery without commit and abort: {record.alias}",
                structured={"error": {"code": "handler_error", "retry": "reconcile_first"}},
                receipt=FacetReceipt("failed", EffectOutcome.UNKNOWN, RetryDirective.RECONCILE_FIRST),
            )
        settled = _settle(record, generation, result)
        return FacetToolOutcome(
            ok=settled.ok, status=settled.status, content=settled.content,
            structured=settled.structured, provider_id=record.source, receipt=settled.receipt,
            affordances=settled.affordances, model_metadata=settled.model_metadata,
            # Reference material the tool declared for the user's side: the kernel delivers it after the batch.
            contexts=tuple(FacetToolContext(
                content=message.content, semantic_kind=message.semantic_kind, metadata=dict(message.metadata), artifact_ids=tuple(message.artifact_ids),
            ) for message in result.context_messages),
            delivery=delivery, captures=tuple(result.snapshot_refs),
        )

    return handler


def facet_descriptor(record: CompiledToolRecord, generation: ToolRegistryGeneration) -> FacetToolDescriptor:
    """Project a compiled declaration independently of its execution owner."""
    search = generation.search_records[record.alias]
    provider = generation.provider_specs.get(record.alias)
    # The built-in and optional shell publish the same model definition.
    # Optional session hints belong to discovery/results, not its cached definition.
    description = record.surface_description if record.alias == "run_shell" else record.compiled_description
    tags: list[str] = []
    for key in _SEARCH_TAG_KEYS:
        value = search[key]
        tags.extend(str(item) for item in (value if isinstance(value, (list, tuple)) else (value,)))
    return FacetToolDescriptor(
        is_parallel_safe=record.execution.is_parallel_safe, lifecycle_access=record.execution.lifecycle_access.value, alias=record.alias,
        canonical=record.canonical_path,
        description=description,
        input_schema=dict(record.input_schema),
        output_schema=dict(record.output_schema),
        next_tool_hints=tuple((hint.name, hint.use_when) for hint in record.guidance.next_tool_hints),
        provider_schema=dict(provider["function"]["input_schema"]) if provider is not None else None,
        mode=record.execution.invocation_mode.value,
        domain=str(search["domain"]),
        namespace=record.namespace,
        family=record.family,
        module_id=record.module_id,
        summary=record.guidance.purpose,
        tags=tuple(dict.fromkeys(item for item in tags if item)),
        provider_id=record.source,
    )


def bind_indirect_handler(
    provider: Any, descriptor: FacetToolDescriptor, *, lifecycle_scope: str, custody: FacetCustodyFactory,
) -> FacetToolHandler:
    """Compile a callback for a new dependency without changing its published contract."""
    module = descriptor.module_id
    subtree = compile_provider_subtree(provider, module_id=module, lifecycle_scope=lifecycle_scope, detachable=True)
    generation = compile_registry_generation(generation_id=1, mounted_subtrees={module: subtree})
    record = generation.indirect_aliases[descriptor.alias]
    if record.binding.target_id != SINGLETON_TARGET or facet_descriptor(record, generation) != descriptor:
        raise NativeToolMountError("dependency binding changed the tool contract")
    _refuse_unsettled(record, custody=True)
    return _facet_handler(record, generation, custody)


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
    exist and be mountable, and nothing else is mounted: not the actions bound
    to a target the provider lists, which a module keeps for its own CLI. A coroutine action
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
    if actions is None and any(node.target_id != SINGLETON_TARGET for node in subtree.nodes):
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
        if record.binding.target_id != SINGLETON_TARGET:
            raise NativeToolMountError(f"{module_id}: targeted capabilities are not mountable: {alias}")
        _refuse_unsettled(record, custody=alias in custody)
        specs.append((
            facet_descriptor(record, generation),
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
