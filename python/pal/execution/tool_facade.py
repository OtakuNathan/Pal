from __future__ import annotations

import json
import re
from enum import Enum
from weakref import WeakKeyDictionary
from typing import Any, Iterable

from pydantic import GetJsonSchemaHandler
from pydantic.json_schema import JsonSchemaValue
from pydantic_core import CoreSchema

from jsonschema.exceptions import ValidationError as JsonSchemaValidationError
from pydantic import BaseModel, ConfigDict, Field, RootModel, TypeAdapter, ValidationError, field_validator, model_validator

from pal.shared.tool_protocol import (
    CompleteResult,
    EffectOutcome,
    FailedResult,
    RejectedResult,
    RetryDirective,
    ToolAffordance,
    ToolInvocationResult,
)


class StrictToolModel(BaseModel):
    """Base contract for Pal-owned tool inputs and outputs."""

    model_config = ConfigDict(strict=True, extra="forbid")

    @classmethod
    def __get_pydantic_json_schema__(cls, core_schema: CoreSchema, handler: GetJsonSchemaHandler) -> JsonSchemaValue:
        schema = handler(core_schema)
        # Legacy omit-only fields use None internally, but reject explicit null.
        # Do not advertise that sentinel as a callable default. Nullable fields
        # retain their null default and explicit-null semantics.
        for name, field in cls.model_fields.items():
            prop = schema.get("properties", {}).get(field.alias or name, {})
            if "default" in prop and prop["default"] is None:
                annotation = field.annotation
                if annotation is None:
                    annotation = type(None)
                try:
                    TypeAdapter(annotation).validate_python(None, strict=True)
                except ValidationError:
                    prop.pop("default")
        return schema


class EmptyToolInput(StrictToolModel):
    pass


class EmptyToolOutput(StrictToolModel):
    pass


class StructuredToolOutput(RootModel[dict[str, Any]]):
    """Strict top-level object for capabilities without a narrower output model.

    This model validates the handler's real top-level object and does not
    invent a compatibility wrapper around provider-defined values.
    """

    model_config = ConfigDict(strict=True)


class McpToolOutput(StrictToolModel):
    """Stable output shape used when an MCP server declares no output schema."""

    content: list[dict[str, Any]] = Field(default_factory=list)
    structured_content: dict[str, Any] | None = None
    is_error: bool = False


_VALIDATION_SCHEMAS: WeakKeyDictionary[type[BaseModel], dict[str, Any]] = WeakKeyDictionary()


def model_validation_schema(model: type[BaseModel]) -> dict[str, Any]:
    """Share compiled JSON only for the lifetime of the declaring model class."""

    cached = _VALIDATION_SCHEMAS.get(model)
    if cached is not None:
        return cached
    return _VALIDATION_SCHEMAS.setdefault(model, model.model_json_schema(mode="validation"))


class InvocationMode(str, Enum):
    DIRECT = "direct"
    INDIRECT = "indirect"


class EffectKind(str, Enum):
    NONE = "none"
    LOCAL_READ = "local_read"
    LOCAL_WRITE = "local_write"
    EXTERNAL_READ = "external_read"
    EXTERNAL_WRITE = "external_write"
    CONTROL = "control"


class Idempotency(str, Enum):
    IDEMPOTENT = "idempotent"
    KEYED_IDEMPOTENT = "keyed_idempotent"
    NON_IDEMPOTENT = "non_idempotent"


class RetryPolicy(str, Enum):
    AUTOMATIC = "automatic"
    RECONCILE_FIRST = "reconcile_first"
    NEVER_AUTOMATIC = "never_automatic"


class PagingMode(str, Enum):
    NEVER = "never"
    SUPPORTED = "supported"


_TOOL_ALIAS_RE = re.compile(r"[A-Za-z0-9_-]{1,64}")


class NextToolHint(StrictToolModel):
    """Stable follow-up shown once per retained source success.

    Declare all generally applicable routes together. If a route needs a
    particular receipt, return a ToolAffordance only on that outcome instead.
    """

    model_config = ConfigDict(strict=True, extra="forbid", frozen=True)

    name: str
    use_when: str

    @model_validator(mode="after")
    def validate_hint(self) -> "NextToolHint":
        if self.name != self.name.strip() or _TOOL_ALIAS_RE.fullmatch(self.name) is None:
            raise ValueError("next tool name must be an exact 1-64 character semantic alias")
        if self.name.startswith(("op_", "intro_")):
            raise ValueError("next tool name must not expose a canonical capability path")
        if not self.use_when.strip():
            raise ValueError("next tool use_when must be non-empty")
        return self


class SearchTermRule(StrictToolModel):
    """Additional words available only with an explicitly named query object."""

    model_config = ConfigDict(strict=True, extra="forbid", frozen=True)
    terms: tuple[str, ...]
    requires_any: tuple[str, ...]

    @field_validator("terms", "requires_any", mode="before")
    @classmethod
    def restore_words(cls, value: Any) -> Any:
        return tuple(value) if isinstance(value, list) else value

    @model_validator(mode="after")
    def validate_words(self) -> "SearchTermRule":
        for words in (self.terms, self.requires_any):
            if (not words or len(set(words)) != len(words)
                    or any(not re.fullmatch(r"[a-z][a-z0-9]*", word) for word in words)):
                raise ValueError("search rule fields require unique lowercase whole words")
        if set(self.terms) & set(self.requires_any):
            raise ValueError("search rule terms cannot trigger themselves")
        return self


class ToolGuidance(StrictToolModel):
    model_config = ConfigDict(strict=True, extra="forbid", frozen=True)

    purpose: str
    use_when: str
    do_not_use_when: str
    # Operation ownership can differ from the implementation module.
    search_domain: str = ""
    search_domain_aliases: tuple[str, ...] = ()
    search_domain_description: str = ""
    # Legacy object forms remain supported. New declarations can also provide
    # reviewed action/object synonyms and explicitly selected operation enums.
    # These fields are internal discovery metadata, never rendered descriptions.
    search_objects: tuple[str, ...] = ()
    search_terms: tuple[str, ...] = ()
    search_enum_fields: tuple[str, ...] = ()
    search_term_rules: tuple[SearchTermRule, ...] = ()
    search_scope_terms: tuple[str, ...] = ()
    # Reviewed user intent phrases, kept separate from the public capability
    # contract. Retrieval may suggest a contract; phrases never grant execution.
    search_intents: tuple[str, ...] = ()
    next_tool_hints: tuple[NextToolHint, ...] = ()

    @field_validator("search_objects", "search_terms", "search_enum_fields",
                     "search_term_rules", "search_scope_terms", "search_intents",
                     "search_domain_aliases", mode="before")
    @classmethod
    def restore_search_objects(cls, value: Any) -> Any:
        # Internal capability specs cross JSON boundaries into worker registries.
        return tuple(value) if isinstance(value, list) else value

    @model_validator(mode="after")
    def validate_guidance(self) -> "ToolGuidance":
        for field_name in ("purpose", "use_when", "do_not_use_when"):
            if not str(getattr(self, field_name)).strip():
                raise ValueError(f"tool guidance {field_name} must be non-empty")
        names = [hint.name for hint in self.next_tool_hints]
        if self.search_domain and not re.fullmatch(r"[a-z][a-z0-9]*", self.search_domain):
            raise ValueError("search_domain must be one lowercase owner name")
        if (self.search_domain_aliases or self.search_domain_description) and not self.search_domain:
            raise ValueError("domain aliases and description require search_domain")
        if (len(self.search_domain_aliases) > 8
                or any(not re.fullmatch(r"[a-z][a-z0-9]*(?:[ _-][a-z0-9]+)*", word)
                       or len(word) > 80 for word in self.search_domain_aliases)):
            raise ValueError("domain aliases require at most eight short lowercase names")
        if len(self.search_domain_description) > 160:
            raise ValueError("search_domain_description must be at most 160 characters")
        normalized_aliases = {re.sub(r"[ _-]+", " ", word) for word in self.search_domain_aliases}
        if len(normalized_aliases) != len(self.search_domain_aliases):
            raise ValueError("domain aliases must be unique after separator normalization")
        if any(not re.fullmatch(r"[a-z][a-z0-9]*", word) for word in self.search_objects):
            raise ValueError("search_objects must contain lowercase whole object words")
        if len(set(self.search_objects)) != len(self.search_objects):
            raise ValueError("search_objects must be unique")
        if any(not re.fullmatch(r"[a-z][a-z0-9]*", word) for word in self.search_terms):
            raise ValueError("search_terms must contain lowercase whole words")
        for field_name, values in (("search_terms", self.search_terms),
                                   ("search_enum_fields", self.search_enum_fields),
                                   ("search_scope_terms", self.search_scope_terms)):
            if len(set(values)) != len(values) or any(not word for word in values):
                raise ValueError(f"{field_name} must contain unique nonempty values")
        if any(not re.fullmatch(r"[a-z][a-z0-9]*", word) for word in self.search_scope_terms):
            raise ValueError("search_scope_terms must contain lowercase whole words")
        if (len(self.search_intents) > 8 or len(set(self.search_intents)) != len(self.search_intents)
                or any(not phrase.strip() or len(phrase) > 160 for phrase in self.search_intents)):
            raise ValueError("search_intents require at most eight unique nonempty phrases of up to 160 characters")
        unconditional = set(self.search_objects) | set(self.search_terms)
        if any(unconditional.intersection(rule.terms) for rule in self.search_term_rules):
            raise ValueError("conditional search terms must not be unconditional")
        if len(names) != len(set(names)):
            raise ValueError("next tool names must be unique within one guidance contract")
        return self


class LifecycleAccess(str, Enum):
    SHARED = "shared"
    EXCLUSIVE = "exclusive"
    OWNER_MANAGED = "owner_managed"


class ToolExecutionSemantics(StrictToolModel):
    model_config = ConfigDict(strict=True, extra="forbid", frozen=True)

    invocation_mode: InvocationMode
    effect_kind: EffectKind
    idempotency: Idempotency
    retry_policy: RetryPolicy
    paging: PagingMode
    is_parallel_safe: bool
    lifecycle_access: LifecycleAccess

    @model_validator(mode="after")
    def validate_retry_safety(self) -> "ToolExecutionSemantics":
        if self.is_parallel_safe and self.lifecycle_access is not LifecycleAccess.SHARED:
            raise ValueError("parallel calls require shared lifecycle access")
        if self.idempotency is Idempotency.NON_IDEMPOTENT and self.retry_policy is RetryPolicy.AUTOMATIC:
            raise ValueError("non_idempotent tools cannot use automatic retry")
        if self.effect_kind is EffectKind.NONE and self.idempotency is not Idempotency.IDEMPOTENT:
            raise ValueError("effect_kind=none must be idempotent")
        return self


class EffectReceipt(StrictToolModel):
    model_config = ConfigDict(strict=True, extra="forbid", frozen=True)

    outcome: EffectOutcome
    receipt: dict[str, Any] = Field(default_factory=dict)


class ToolHandlerResult(StrictToolModel):
    """Successful handler return with an optional, explicit effect receipt."""

    output: Any
    llm_text: str = ""
    effect_receipt: EffectReceipt | None = None
    affordances: list[ToolAffordance] = Field(default_factory=list)
    recovery_hint: str = ""


class ToolExecutionError(RuntimeError):
    """Handler failure that may carry a trustworthy effect receipt."""

    def __init__(
        self,
        message: str,
        *,
        error_code: str = "handler_failed",
        effect_receipt: EffectReceipt | None = None,
        affordances: list[ToolAffordance] | None = None,
        details: dict[str, Any] | None = None,
        recovery_hint: str = "",
        retry: RetryDirective | None = None,
    ) -> None:
        super().__init__(message)
        # This message is authored at the operation boundary. Its chained
        # exception is private evidence, not a replacement for owner semantics.
        self.public_reason = str(message)
        self.error_code = str(error_code or "handler_failed")
        self.effect_receipt = effect_receipt
        self.affordances = list(affordances or ())
        self.details = dict(details or {})
        self.recovery_hint = str(recovery_hint or "")
        self.retry = retry


class ToolRejectedError(ValueError):
    """Pre-effect refusal with a correctable input or state precondition."""

    def __init__(
        self,
        message: str,
        *,
        error_code: str = "rejected",
        retry: RetryDirective = RetryDirective.CORRECT_INPUT,
        affordances: list[ToolAffordance] | None = None,
        details: dict[str, Any] | None = None,
        recovery_hint: str = "",
    ) -> None:
        super().__init__(message)
        self.public_reason = str(message)
        self.error_code = str(error_code or "rejected")
        self.retry = retry
        self.affordances = list(affordances or ())
        self.details = dict(details or {})
        self.recovery_hint = str(recovery_hint or "")


def validate_output(model: type[BaseModel], value: Any) -> BaseModel:
    """Use one adapter for Pydantic instances, dictionaries, and JSON strings."""

    if isinstance(value, str):
        return model.model_validate_json(value, strict=True)
    if isinstance(value, BaseModel):
        value = value.model_dump(mode="python")
    return model.model_validate(value, strict=True)


def dump_output(model: BaseModel) -> Any:
    """Keep explicit nulls while omitting unused optional null defaults."""
    return model.model_dump(mode="json", exclude=_unset_null_exclusions(model))


def dump_input(model: BaseModel) -> Any:
    """Retain nested defaults and explicit nulls without adding omit-only fields."""
    return model.model_dump(mode="python", exclude=_unset_null_exclusions(model))


def _unset_null_exclusions(value: Any) -> dict[Any, Any]:
    if isinstance(value, RootModel):
        return _unset_null_exclusions(value.root)
    if isinstance(value, BaseModel):
        exclusions: dict[str, Any] = {}
        for name, item in value:
            if item is None and name not in value.model_fields_set:
                exclusions[name] = True
            elif nested := _unset_null_exclusions(item):
                exclusions[name] = nested
        return exclusions
    items: Iterable[tuple[Any, Any]]
    if isinstance(value, dict):
        items = value.items()
    elif isinstance(value, (list, tuple)):
        items = enumerate(value)
    else:
        return {}
    return {key: nested for key, item in items if (nested := _unset_null_exclusions(item))}


def derive_retry_directive(
    semantics: ToolExecutionSemantics,
    outcome: EffectOutcome,
    *,
    correctable_input: bool = False,
) -> RetryDirective:
    if correctable_input:
        return RetryDirective.CORRECT_INPUT
    if semantics.retry_policy is RetryPolicy.NEVER_AUTOMATIC:
        return RetryDirective.DO_NOT_RETRY
    if outcome in {EffectOutcome.NONE, EffectOutcome.NOT_STARTED, EffectOutcome.NOT_APPLIED}:
        return RetryDirective.SAFE
    if outcome is EffectOutcome.UNKNOWN:
        if semantics.idempotency is Idempotency.NON_IDEMPOTENT:
            return RetryDirective.RECONCILE_FIRST
        return (
            RetryDirective.RECONCILE_FIRST
            if semantics.retry_policy is RetryPolicy.RECONCILE_FIRST
            else RetryDirective.SAFE
        )
    if semantics.idempotency is Idempotency.NON_IDEMPOTENT and outcome is EffectOutcome.APPLIED:
        return RetryDirective.DO_NOT_RETRY
    if semantics.retry_policy is RetryPolicy.RECONCILE_FIRST:
        return RetryDirective.RECONCILE_FIRST
    return RetryDirective.SAFE


def compile_tool_description(
    *,
    alias: str,
    guidance: ToolGuidance,
    execution: ToolExecutionSemantics,
    input_schema: dict[str, Any],
    output_schema: dict[str, Any],
    example: dict[str, Any] | None,
    next_tool_lines: tuple[str, ...] = (),
) -> str:
    execution_description = (
        "Execution semantics: "
        f"effect_kind={execution.effect_kind.value}; "
        f"idempotency={execution.idempotency.value}; "
        f"retry_policy={execution.retry_policy.value}; "
    )
    if alias == "call_tool":
        execution_description = "Execution semantics: those of the target alias; see its search hit or man_tool."
    sections = [
        f"Purpose: {guidance.purpose.strip()}",
        f"Use when: {guidance.use_when}",
        f"Do not use when: {guidance.do_not_use_when}",
        execution_description,
    ]
    if example is not None:
        sections.append(f"Valid example: {json.dumps(example, ensure_ascii=False, sort_keys=True)}")
    if next_tool_lines:
        sections.append("Possible next tools:\n" + "\n".join(f"- {line}" for line in next_tool_lines))
    return "\n".join(sections)


def rejection(
    error_code: str,
    error: str,
    *,
    retry: RetryDirective = RetryDirective.CORRECT_INPUT,
    affordances: list[ToolAffordance] | None = None,
    details: dict[str, Any] | None = None,
    recovery_hint: str = "",
) -> RejectedResult:
    return RejectedResult(
        error_code=error_code,
        error=error,
        retry=retry,
        llm_text=error,
        affordances=list(affordances or ()),
        details=dict(details or {}),
        recovery_hint=str(recovery_hint or ""),
    )


def validation_error_details(exc: ValidationError) -> dict[str, Any]:
    # Custom validators can carry a ValueError in ctx. Pydantic's JSON encoder
    # serializes that context; errors() leaves the exception object in the wire result.
    return {"validation_errors": json.loads(exc.json(include_url=False, include_input=False))}


def render_invalid_arguments(alias: str, exc: Exception, input_schema: dict[str, Any]) -> str:
    """State what is wrong with the arguments and what the tool accepts."""

    problems: list[str] = []
    if isinstance(exc, ValidationError):
        for error in validation_error_details(exc)["validation_errors"]:
            location = _argument_location(error.get("loc") or ())
            kind = str(error.get("type") or "")
            if kind == "missing":
                message = "missing required field"
            elif kind == "extra_forbidden":
                message = "unexpected field; this tool does not accept it"
            else:
                message = str(error.get("msg") or kind)
            problems.append(f"- {location}: {message}" if location else f"- {message}")
    elif isinstance(exc, JsonSchemaValidationError):
        location = _argument_location(tuple(exc.absolute_path))
        problems.append(f"- {location}: {exc.message}" if location else f"- {exc.message}")
    else:
        problems.append(f"- {exc}")
    lines = [f"Invalid arguments for {alias}:", *problems]
    properties = input_schema.get("properties") if isinstance(input_schema, dict) else None
    if isinstance(properties, dict) and properties:
        accepted = f"Accepted fields: {', '.join(properties)}"
        required = [name for name in input_schema.get("required") or () if name in properties]
        if required:
            accepted += f" (required: {', '.join(required)})"
        lines.append(accepted + ".")
    return "\n".join(lines)


def _argument_location(location: Any) -> str:
    rendered = ""
    for part in location:
        if isinstance(part, int):
            rendered += f"[{part}]"
        else:
            rendered += f".{part}" if rendered else str(part)
    return rendered


__all__ = [
    "CompleteResult",
    "EffectKind",
    "EffectOutcome",
    "EffectReceipt",
    "EmptyToolInput",
    "EmptyToolOutput",
    "FailedResult",
    "Idempotency",
    "InvocationMode",
    "McpToolOutput",
    "NextToolHint",
    "PagingMode",
    "RejectedResult",
    "RetryDirective",
    "RetryPolicy",
    "StrictToolModel",
    "StructuredToolOutput",
    "ToolAffordance",
    "ToolExecutionSemantics",
    "ToolGuidance",
    "ToolHandlerResult",
    "ToolExecutionError",
    "ToolRejectedError",
    "ToolInvocationResult",
    "compile_tool_description",
    "derive_retry_directive",
    "model_validation_schema",
    "rejection",
    "validate_output",
]
