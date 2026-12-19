from __future__ import annotations

import hashlib
import json
import re
from collections.abc import Mapping
from dataclasses import dataclass, field, replace
from types import MappingProxyType
from typing import Any

from jsonschema import Draft202012Validator
from pydantic import BaseModel

from pal.execution.contracts import CapabilityDescriptor
from pal.execution.immutable_values import FrozenDict, FrozenList, _deep_freeze
from pal.execution.discovery_catalog import CatalogFactory, DiscoveryCatalogPort
from pal.execution.dispatch import DispatchFactory, DispatchPort, PythonDispatch
from pal.execution.result_rules import PYTHON_RESULT_RULES, ResultRulesPort
from pal.execution.discovery_terms import discovery_vocabulary, search_domain_catalog, render_search_domain_prompt, tool_domain, validate_search_rules
from pal.execution.tool_presentation import compact_input_contract, native_input_contract
from pal.execution.tool_facade import (
    EffectKind,
    InvocationMode,
    McpToolOutput,
    ToolExecutionSemantics,
    ToolGuidance,
    compile_tool_description,
    model_validation_schema,
)
from pal.shared.result_rendering import render_structured_for_llm
from pal.shared.tool_protocol import ToolSuccessHint
from pal.shared.capability_forest import BindingAdmissionPort, BoundCapabilityAction, MountedSubtreeHandle, SINGLETON_TARGET


@dataclass(frozen=True, slots=True)
class ToolHintSignature:
    name: str
    signature: str
    use_when: str


@dataclass(frozen=True)
class CompiledToolRecord:
    alias: str
    canonical_path: str
    target_id: str
    descriptor_name: str
    module_id: str
    family: str
    namespace: str
    tags: tuple[str, ...]
    source: str
    search_document: str
    compiled_description: str
    guidance: ToolGuidance
    execution: ToolExecutionSemantics
    input_model: type[BaseModel] | None
    output_model: type[BaseModel] | None
    input_schema: dict[str, Any]
    output_schema: dict[str, Any]
    example: dict[str, Any] | None
    binding: BoundCapabilityAction
    is_mcp: bool = False
    requires_effect_receipt: bool = False
    result_rules: ResultRulesPort = field(default=PYTHON_RESULT_RULES, compare=False, repr=False)
    next_tool_signatures: tuple[ToolHintSignature, ...] = ()
    surface_description: str = ""
    success_hint: ToolSuccessHint | None = field(default=None, init=False, repr=False, compare=False)

    def __post_init__(self) -> None:
        if self.next_tool_signatures:
            body = render_structured_for_llm([
                {"name": hint.name, "signature": hint.signature, "use_when": hint.use_when}
                for hint in self.next_tool_signatures
            ])
            object.__setattr__(self, "success_hint", ToolSuccessHint(self.alias, body))

    @property
    def native_function(self) -> bool:
        """Explicit owner opt-in to a native schema, independent of routing."""
        return self.binding.descriptor.metadata.get("native_function") is True

    def compact_input_shape(self) -> dict[str, Any]:
        properties = self.input_schema.get("properties")
        required = self.input_schema.get("required")
        return {
            "type": self.input_schema.get("type", "object"),
            "properties": sorted(properties) if isinstance(properties, dict) else [],
            "required": list(required) if isinstance(required, list) else [],
        }


@dataclass(frozen=True)
class FrozenCapabilityForest:
    nodes: MappingProxyType
    by_module: MappingProxyType


@dataclass(frozen=True)
class FrozenHydratedCapabilityNode:
    node_id: str
    namespace: str
    scope: str
    kind: str
    module_id: str
    source: str
    target_kind: str
    target_id: str
    target_label: str
    metadata: Any
    children: tuple[str, ...]
    bound_action_keys: tuple[tuple[str, str], ...]
    search_record_ids: tuple[str, ...]


@dataclass(frozen=True)
class FrozenMountedSubtree:
    module_id: str
    nodes: tuple[FrozenHydratedCapabilityNode, ...]
    descriptors: tuple[CapabilityDescriptor, ...]
    bound_actions: tuple[BoundCapabilityAction, ...]
    node_ids: tuple[str, ...]
    bound_action_keys: tuple[tuple[str, str], ...]
    search_record_ids: tuple[str, ...]
    admission: BindingAdmissionPort
    mounted: bool = True


@dataclass(frozen=True)
class FrozenCapabilityIndex:
    records: MappingProxyType
    aliases: MappingProxyType
    by_module: MappingProxyType
    by_canonical: MappingProxyType
    dispatch: DispatchPort = field(compare=False, repr=False)

    def canonical_path_for(self, alias: str) -> str:
        normalized = str(alias or "").strip()
        return self.dispatch.canonical(normalized)


@dataclass(frozen=True)
class FrozenBoundActionIndex:
    actions: MappingProxyType
    dispatch: DispatchPort = field(compare=False, repr=False)

    def get(self, canonical_path: str, target_id: str) -> BoundCapabilityAction | None:
        return self.dispatch.binding(canonical_path, target_id)


@dataclass(frozen=True)
class FrozenCapabilityRegistry:
    descriptors: MappingProxyType
    by_module: MappingProxyType


@dataclass(frozen=True)
class ToolRegistryGeneration:
    generation_id: int
    generation_hash: str
    forest: FrozenCapabilityForest
    canonical_bindings: FrozenBoundActionIndex
    capability_index: FrozenCapabilityIndex
    capability_registry: FrozenCapabilityRegistry
    direct_aliases: MappingProxyType
    indirect_aliases: MappingProxyType
    search_records: Mapping[str, Any]
    provider_specs: Mapping[str, Any]
    mounted_subtrees: MappingProxyType
    dispatch: DispatchPort = field(compare=False, repr=False)
    dispatch_factory: DispatchFactory = field(compare=False, repr=False)
    result_rules: ResultRulesPort = field(default=PYTHON_RESULT_RULES, compare=False, repr=False)
    catalog: DiscoveryCatalogPort | None = field(default=None, compare=False, repr=False)
    catalog_factory: CatalogFactory | None = field(default=None, compare=False, repr=False)

    @classmethod
    def empty(cls, dispatch_factory: DispatchFactory | None = None, result_rules: ResultRulesPort = PYTHON_RESULT_RULES, catalog_factory: CatalogFactory | None = None) -> "ToolRegistryGeneration":
        return compile_registry_generation(
            generation_id=0,
            mounted_subtrees={},
            dispatch_factory=dispatch_factory, result_rules=result_rules, catalog_factory=catalog_factory,
        )

    def provider_contracts(self) -> list[dict[str, Any]]:
        if self.catalog is not None:
            return self.catalog.provider_contracts()
        return [dict(self.provider_specs[alias]) for alias in sorted(self.provider_specs)]

    def visible_domains(self) -> Mapping[str, Any]:
        if self.catalog is not None:
            return self.catalog.domain_catalog()
        return search_domain_catalog(self.search_records)

    def domain_prompt(self) -> str:
        if self.catalog is not None:
            compiled = self.catalog.domain_prompt()
            if compiled is not None:
                return compiled
        return render_search_domain_prompt(self.visible_domains())

    def record_for_alias(self, alias: str) -> CompiledToolRecord | None:
        normalized = str(alias or "").strip()
        return self.dispatch.select(normalized, None)[1]

    def success_hint_for_alias(self, alias: str) -> ToolSuccessHint | None:
        # Read-only catalog guidance, not another dispatch or permission
        # check. Both immutable alias maps are part of this generation.
        normalized = alias.strip()
        record = self.direct_aliases.get(normalized) or self.indirect_aliases.get(normalized)
        hint = record.success_hint if record is not None else None
        if hint is not None and hint.alias != alias:
            return ToolSuccessHint(alias, hint.body)
        return hint

    def project_llm_text(self, value: object) -> str:
        text = str(value or "")
        if self.catalog is not None:
            projected = self.catalog.project_text(text)
            if projected is not None:
                return projected
        translations = _unambiguous_alias_translations(self.capability_index.aliases)
        return _project_llm_text(text, translations, unknown="redact")


def compile_registry_generation(
    *,
    generation_id: int,
    mounted_subtrees: dict[str, MountedSubtreeHandle],
    dispatch_factory: DispatchFactory | None = None,
    result_rules: ResultRulesPort = PYTHON_RESULT_RULES,
    catalog_factory: CatalogFactory | None = None,
) -> ToolRegistryGeneration:
    nodes: dict[str, Any] = {}
    forest_by_module: dict[str, list[str]] = {}
    descriptors: dict[str, CapabilityDescriptor] = {}
    descriptor_by_module: dict[str, list[str]] = {}
    by_canonical: dict[str, list[str]] = {}
    bindings: dict[tuple[str, str], BoundCapabilityAction] = {}

    for subtree_key in sorted(mounted_subtrees):
        subtree = mounted_subtrees[subtree_key]
        for node in subtree.nodes:
            if node.node_id in nodes:
                raise ValueError(f"capability node already mounted: {node.node_id}")
            nodes[node.node_id] = node
            forest_by_module.setdefault(node.module_id, []).append(node.node_id)
        for descriptor in subtree.descriptors:
            existing = descriptors.get(descriptor.name)
            if existing is not None and existing != descriptor:
                shared_aliases = set(existing.aliases) & set(descriptor.aliases)
                same_targeted_action = (
                    shared_aliases
                    and existing.canonical_path == descriptor.canonical_path
                    and existing.metadata.get("target_argument") == descriptor.metadata.get("target_argument")
                    and bool(existing.metadata.get("target_argument"))
                )
                if same_targeted_action:
                    _assert_compatible_target_descriptors(existing, descriptor)
                    descriptor_names = descriptor_by_module.setdefault(descriptor.module_id, [])
                    if descriptor.name not in descriptor_names:
                        descriptor_names.append(descriptor.name)
                    continue
                if shared_aliases:
                    alias = sorted(shared_aliases)[0]
                    raise ValueError(
                        f"tool alias conflict in generation: {alias} -> "
                        f"{existing.canonical_path}, {descriptor.canonical_path}"
                    )
                raise ValueError(
                    f"capability descriptor name already registered: {descriptor.name}"
                )
            descriptors[descriptor.name] = descriptor
            descriptor_by_module.setdefault(descriptor.module_id, []).append(descriptor.name)
            canonical_path = str(descriptor.canonical_path or descriptor.name).strip()
            by_canonical.setdefault(canonical_path, []).append(descriptor.name)
        for action in subtree.bound_actions:
            key = (str(action.canonical_path).strip(), str(action.target_id or SINGLETON_TARGET))
            if key in bindings:
                raise ValueError(f"canonical capability binding already registered: {key[0]} target={key[1]}")
            bindings[key] = action

    direct_aliases: dict[str, CompiledToolRecord] = {}
    indirect_aliases: dict[str, CompiledToolRecord] = {}
    alias_to_canonical: dict[str, str] = {}
    search_records: dict[str, dict[str, Any]] = {}
    provider_specs: dict[str, dict[str, Any]] = {}

    for descriptor_name in sorted(descriptors):
        descriptor = descriptors[descriptor_name]
        canonical_path = str(descriptor.canonical_path or descriptor.name).strip()
        target_id = str(descriptor.target_id or SINGLETON_TARGET)
        binding = bindings.get((canonical_path, target_id))
        if binding is None and descriptor.metadata.get("target_argument"):
            binding = next(
                (
                    candidate
                    for (candidate_path, _candidate_target), candidate in sorted(bindings.items())
                    if candidate_path == canonical_path
                ),
                None,
            )
        if binding is None:
            raise ValueError(f"missing canonical binding: {canonical_path} target={target_id}")
        record = _compile_record(descriptor, binding)
        result_rules.prepare(record.execution, record.requires_effect_receipt)
        record = replace(record, result_rules=result_rules)
        alias = record.alias
        if alias in alias_to_canonical:
            if alias_to_canonical[alias] != canonical_path:
                raise ValueError(
                    f"tool alias conflict in generation: {alias} -> "
                    f"{alias_to_canonical[alias]}, {canonical_path}"
                )
            existing = direct_aliases.get(alias) or indirect_aliases.get(alias)
            if existing is None:
                raise ValueError(f"tool alias {alias!r} has no compiled record")
            _assert_compatible_target_records(existing, record)
            continue
        if alias == canonical_path:
            raise ValueError(f"tool alias exposes canonical path: {alias}")
        alias_to_canonical[alias] = canonical_path
        target = direct_aliases if record.execution.invocation_mode is InvocationMode.DIRECT else indirect_aliases
        target[alias] = record
    # Descriptors are compiled before the generation-wide alias table exists.
    # Once it is complete, render next-tool routing against the exact surface,
    # derive the search document, and translate Pal-owned routing prose.
    # Schema literals, examples, and external MCP prose are opaque data.
    for table in (direct_aliases, indirect_aliases):
        for alias, record in tuple(table.items()):
            translations = _unambiguous_alias_translations(
                alias_to_canonical,
                preferred=(record.alias, record.canonical_path),
            )
            unknown = "preserve" if record.is_mcp else "raise"
            guidance = record.guidance if record.is_mcp else record.guidance.model_copy(update={
                key: _project_llm_text(value, translations, unknown=unknown)
                for key, value in record.guidance.model_dump(include={
                    "purpose", "use_when", "do_not_use_when"
                }).items()
            })
            next_tool_lines = _compile_next_tool_lines(
                record,
                direct_aliases=direct_aliases,
                indirect_aliases=indirect_aliases,
            )
            signatures = _compile_next_tool_signatures(record, direct_aliases, indirect_aliases)
            surface_description = compile_tool_description(
                alias=alias, guidance=guidance, execution=record.execution,
                input_schema=record.input_schema, output_schema=record.output_schema, example=record.example,
            )
            compiled_description = compile_tool_description(
                alias=record.alias,
                guidance=guidance,
                execution=record.execution,
                input_schema=record.input_schema,
                output_schema=record.output_schema,
                example=record.example,
                next_tool_lines=next_tool_lines,
            )
            table[alias] = replace(
                record,
                guidance=guidance,
                compiled_description=compiled_description,
                surface_description=surface_description, next_tool_signatures=signatures,
                search_document=(_compile_search_document(record) if record.is_mcp else _project_llm_text(
                    _compile_search_document(record),
                    translations,
                    unknown=unknown,
                )),
                input_schema=_deep_freeze(record.input_schema if record.is_mcp else
                    _project_llm_schema(record.input_schema, translations)),
                output_schema=_deep_freeze(record.output_schema if record.is_mcp else
                    _project_llm_schema(record.output_schema, translations)),
            )
    search_records.clear()
    provider_specs.clear()
    for alias in sorted(alias_to_canonical):
        record = direct_aliases.get(alias) or indirect_aliases[alias]
        vocabulary = discovery_vocabulary(record.guidance, record.input_schema)
        validate_search_rules(alias, record.guidance, vocabulary)
        search_records[alias] = {
            "alias": alias,
            "domain": tool_domain(alias, record.module_id, declared_domain=record.guidance.search_domain),
            "search_domain_aliases": record.guidance.search_domain_aliases,
            "search_domain_description": record.guidance.search_domain_description,
            "search_objects": record.guidance.search_objects,
            "search_terms": vocabulary,
            "search_auxiliary_terms": discovery_vocabulary(record.guidance, record.input_schema, include_objects=False),
            "search_term_rules": [rule.model_dump(mode="json") for rule in record.guidance.search_term_rules],
            "search_scope_terms": record.guidance.search_scope_terms,
            "search_intents": record.guidance.search_intents,
            "search_text": record.search_document,
            "invocation_mode": record.execution.invocation_mode.value,
            "input_shape": record.compact_input_shape(),
            "input_contract": compact_input_contract(record.input_schema),
            "purpose": record.guidance.purpose,
            "use_when": record.guidance.use_when,
            "do_not_use_when": record.guidance.do_not_use_when,
            "execution": ({"inherits": "target_alias", "guidance": "Use the target alias's execution semantics from its search hit or man_tool."}
                          if alias == "call_tool" else
                          record.execution.model_dump(mode="json", exclude={"invocation_mode"})),
            "namespace": record.namespace,
            "family": record.family,
            "module_id": record.module_id,
            "tags": list(record.tags),
        }
        if record.execution.invocation_mode is InvocationMode.DIRECT or record.native_function:
            provider_specs[alias] = {
                "type": "function",
                "function": {
                    "name": alias,
                    "description": record.surface_description,
                    "input_schema": (native_input_contract(record.input_schema) if record.native_function
                                     else compact_input_contract(record.input_schema)),
                },
            }

    domains = search_domain_catalog(search_records)  # Reject ambiguous ownership before publication.
    stable = {
        "presentation_version": 2,
        "provider_specs": provider_specs,
        "aliases": [
            {
                "alias": alias,
                "canonical_path": alias_to_canonical[alias],
                "mode": (direct_aliases.get(alias) or indirect_aliases[alias]).execution.invocation_mode.value,
                "native_function": (direct_aliases.get(alias) or indirect_aliases[alias]).native_function,
                "input": (direct_aliases.get(alias) or indirect_aliases[alias]).input_schema,
                "output": (direct_aliases.get(alias) or indirect_aliases[alias]).output_schema,
                "description": (direct_aliases.get(alias) or indirect_aliases[alias]).compiled_description,
                "discovery": {key: search_records[alias][key] for key in (
                    "search_terms", "search_auxiliary_terms", "search_objects", "search_term_rules", "search_scope_terms", "search_intents",
                    "domain", "search_domain_aliases", "search_domain_description",
                    "module_id", "namespace", "family", "tags")},
            }
            for alias in sorted(alias_to_canonical)
        ]
    }
    generation_hash = hashlib.sha256(
        json.dumps(stable, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode("utf-8")
    ).hexdigest()
    immutable_descriptors = {
        name: _freeze_descriptor(descriptor)
        for name, descriptor in descriptors.items()
    }
    immutable_nodes = {
        node_id: _freeze_node(node)
        for node_id, node in nodes.items()
    }
    immutable_bindings = {
        key: replace(action, descriptor=immutable_descriptors[action.descriptor.name])
        for key, action in bindings.items()
    }
    direct_aliases = {
        alias: _freeze_record(record, immutable_descriptors)
        for alias, record in direct_aliases.items()
    }
    indirect_aliases = {
        alias: _freeze_record(record, immutable_descriptors)
        for alias, record in indirect_aliases.items()
    }
    immutable_subtrees = {
        key: _freeze_subtree(
            subtree,
            nodes=immutable_nodes,
            descriptors=immutable_descriptors,
            bindings=immutable_bindings,
        )
        for key, subtree in mounted_subtrees.items()
    }
    frozen_records = _freeze_mapping(immutable_descriptors)
    frozen_by_module = _freeze_sequence_mapping(descriptor_by_module)
    frozen_direct = _freeze_mapping(direct_aliases)
    frozen_indirect = _freeze_mapping(indirect_aliases)
    frozen_bindings = _freeze_mapping(immutable_bindings)
    factory = dispatch_factory or PythonDispatch
    catalog = None
    if catalog_factory is not None:
        contracts = {alias: tool_read_contract(record)
                     for alias, record in {**frozen_direct, **frozen_indirect}.items()}
        catalog = catalog_factory(generation_id, search_records, provider_specs, contracts, domains, alias_to_canonical)
    frozen_specs = catalog.provider_specs if catalog is not None else _freeze_mapping(provider_specs)
    dispatch = factory(generation_id, frozen_direct, frozen_indirect, frozen_bindings, frozen_specs)
    return ToolRegistryGeneration(
        generation_id=generation_id,
        generation_hash=generation_hash,
        forest=FrozenCapabilityForest(
            nodes=_freeze_mapping(immutable_nodes),
            by_module=_freeze_sequence_mapping(forest_by_module),
        ),
        canonical_bindings=FrozenBoundActionIndex(actions=frozen_bindings, dispatch=dispatch),
        capability_index=FrozenCapabilityIndex(
            records=frozen_records,
            aliases=_freeze_mapping(alias_to_canonical),
            by_module=frozen_by_module,
            by_canonical=_freeze_sequence_mapping(by_canonical),
            dispatch=dispatch,
        ),
        capability_registry=FrozenCapabilityRegistry(
            descriptors=frozen_records,
            by_module=frozen_by_module,
        ),
        direct_aliases=frozen_direct,
        indirect_aliases=frozen_indirect,
        search_records=catalog.search_records if catalog is not None else _freeze_mapping(search_records),
        provider_specs=frozen_specs,
        mounted_subtrees=_freeze_mapping(immutable_subtrees),
        dispatch=dispatch,
        dispatch_factory=factory,
        result_rules=result_rules,
        catalog=catalog, catalog_factory=catalog_factory,
    )


def tool_read_contract(record: CompiledToolRecord) -> dict[str, Any]:
    return {
        "alias": record.alias,
        "invocation_mode": record.execution.invocation_mode.value,
        "description": record.compiled_description,
        "example": dict(record.example) if record.example is not None else None,
        "input_schema": dict(record.input_schema),
        "output_schema": dict(record.output_schema),
    }


def _compile_record(
    descriptor: CapabilityDescriptor,
    binding: BoundCapabilityAction,
) -> CompiledToolRecord:
    metadata = dict(descriptor.metadata or {})
    declared_aliases = tuple(str(value or "").strip() for value in descriptor.aliases)
    if len(declared_aliases) != 1 or not declared_aliases[0]:
        raise ValueError(
            f"tool {descriptor.canonical_path or descriptor.name!r} must declare exactly one non-empty alias"
        )
    alias = declared_aliases[0]
    if len(alias) > 64 or re.fullmatch(r"[A-Za-z0-9_-]+", alias) is None:
        raise ValueError(f"invalid tool alias {alias!r}; expected 1-64 characters from [A-Za-z0-9_-]")
    if alias.startswith(("op_", "intro_")):
        raise ValueError(f"tool alias {alias!r} uses the reserved canonical-path namespace")
    canonical_path = str(descriptor.canonical_path or descriptor.name).strip()
    is_mcp = (
        isinstance(metadata.get("mcp"), dict)
        and metadata["mcp"].get("kind") in {"tool", "prompt_render"}
    )

    if is_mcp:
        input_model = None
        output_model = None
        input_schema = dict(descriptor.mcp_input_schema or {"type": "object", "properties": {}})
        output_schema = dict(descriptor.mcp_output_schema or model_validation_schema(McpToolOutput))
        Draft202012Validator.check_schema(input_schema)
        Draft202012Validator.check_schema(output_schema)
        examples = ()
        if descriptor.execution is None:
            raise TypeError(f"MCP capability {alias!r} requires guidance and execution semantics")
        guidance = descriptor.guidance
        execution = descriptor.execution
    else:
        input_model = descriptor.InputModel
        output_model = descriptor.OutputModel
        if input_model is None or output_model is None:
            raise TypeError(f"internal capability {alias!r} requires InputModel and OutputModel")
        input_schema = model_validation_schema(input_model)
        output_schema = model_validation_schema(output_model)
        configured_examples = descriptor.examples
        examples = tuple(dict(item) for item in configured_examples if isinstance(item, dict))
        if input_schema.get("properties") and not examples:
            raise ValueError(
                f"non-empty InputModel for {alias!r} requires at least one example"
            )
        if descriptor.execution is None:
            raise TypeError(f"internal capability {alias!r} requires guidance and execution semantics")
        guidance = descriptor.guidance
        execution = descriptor.execution

    # Generated placeholders exercise schema validation only. They are not
    # task examples and can violate business constraints (e.g. a no-op edit).
    example = dict(examples[0]) if examples and not descriptor.metadata.get("examples_generated") else None
    for candidate in examples:
        if input_model is not None:
            input_model.model_validate(candidate, strict=True)
        else:
            Draft202012Validator(input_schema).validate(candidate)
    compiled_description = compile_tool_description(
        alias=alias,
        guidance=guidance,
        execution=execution,
        input_schema=input_schema,
        output_schema=output_schema,
        example=example,
    )
    return CompiledToolRecord(
        alias=alias,
        canonical_path=canonical_path,
        target_id=str(descriptor.target_id or SINGLETON_TARGET),
        descriptor_name=descriptor.name,
        module_id=descriptor.module_id,
        family=descriptor.family,
        namespace=str(metadata.get("namespace") or ""),
        tags=tuple(str(item).strip() for item in metadata.get("tags", ()) if str(item).strip()),
        source=descriptor.source,
        search_document="",
        compiled_description=compiled_description,
        guidance=guidance,
        execution=execution,
        input_model=input_model,
        output_model=output_model,
        input_schema=input_schema,
        output_schema=output_schema,
        example=example,
        binding=binding,
        is_mcp=is_mcp,
        requires_effect_receipt=execution.effect_kind is not EffectKind.NONE,
    )


def _compile_next_tool_lines(
    record: CompiledToolRecord,
    *,
    direct_aliases: Mapping[str, CompiledToolRecord],
    indirect_aliases: Mapping[str, CompiledToolRecord],
) -> tuple[str, ...]:
    lines: list[str] = []
    for hint in record.guidance.next_tool_hints:
        if hint.name == record.alias:
            raise ValueError(f"tool {record.alias!r} must not point to itself as a next tool")
        if hint.name in direct_aliases:
            route = "direct"
        elif hint.name in indirect_aliases:
            route = "native function" if indirect_aliases[hint.name].native_function else "indirect"
        elif (
            not record.is_mcp
            and not record.binding.descriptor.detachable
            and not record.binding.descriptor.metadata.get("allow_missing_next_tool_hints")
        ):
            raise ValueError(
                f"non-detachable tool {record.alias!r} points to unknown next-tool alias {hint.name!r}"
            )
        else:
            # Optional and role-scoped relations remain authored on the
            # descriptor for future generations. Do not expose an unavailable
            # alias or ask the model to search for it in this same view.
            continue
        lines.append(f"`{hint.name}` ({route}) — {hint.use_when.strip()}")
    return tuple(lines)


def _signature_type(schema: Any) -> str:
    if not isinstance(schema, Mapping):
        return "value"
    kind = schema.get("type")
    if isinstance(kind, str):
        return kind
    if isinstance(kind, (tuple, list)):
        return " | ".join(str(value) for value in kind)
    choices = schema.get("anyOf") or schema.get("oneOf")
    if isinstance(choices, (tuple, list)):
        return " | ".join(dict.fromkeys(_signature_type(choice) for choice in choices))
    return "value"


def compile_tool_hint_signature(name: str, use_when: str, schema: Mapping[str, Any], *, direct: bool) -> ToolHintSignature:
    """Render only field names and types from the mounted target contract."""
    properties = schema.get("properties") or {}
    required = frozenset(schema.get("required") or ())
    fields = []
    if isinstance(properties, Mapping):
        # Never guess concrete argument values, including defaults or enum members.
        keys = sorted(properties, key=lambda key: (key not in required, key))
        for key in keys[:12]:
            fields.append(f"{key}{'' if key in required else '?'}: {_signature_type(properties[key])}")
        if len(keys) > 12:
            fields.append("...")
    if schema.get("type") not in (None, "object"):
        fields = [_signature_type(schema)]
    params = ", ".join(fields)
    if direct:
        signature = f"{name}({params})"
    else:
        signature = f"call_tool(name={json.dumps(name)}, args={{{params}}})"
    return ToolHintSignature(name, signature, use_when.strip())


def _compile_next_tool_signatures(
    record: CompiledToolRecord,
    direct_aliases: Mapping[str, CompiledToolRecord],
    indirect_aliases: Mapping[str, CompiledToolRecord],
) -> tuple[ToolHintSignature, ...]:
    """Compile unbound call syntax from authored schemas once per registry."""
    signatures = []
    for hint in record.guidance.next_tool_hints:
        target = direct_aliases.get(hint.name) or indirect_aliases.get(hint.name)
        if target is None:
            continue  # availability validated by _compile_next_tool_lines
        signatures.append(compile_tool_hint_signature(
            hint.name, hint.use_when, target.input_schema, direct=hint.name in direct_aliases or target.native_function,
        ))
    return tuple(signatures)


def _compile_search_document(record: CompiledToolRecord) -> str:
    return " ".join(
        part
        for part in (
            record.alias,
            record.family,
            record.module_id,
            *record.tags,
        )
        if str(part or "").strip()
    )


def _assert_compatible_target_records(
    existing: CompiledToolRecord,
    candidate: CompiledToolRecord,
) -> None:
    """One public alias may fan out only across equivalent target bindings."""

    target_argument = str(existing.binding.descriptor.metadata.get("target_argument") or "")
    candidate_argument = str(candidate.binding.descriptor.metadata.get("target_argument") or "")
    if not target_argument or target_argument != candidate_argument:
        raise ValueError(
            f"tool alias conflict in generation: {existing.alias} -> incompatible target routing"
        )
    if existing.execution != candidate.execution:
        raise ValueError(
            f"tool alias conflict in generation: {existing.alias} -> incompatible execution semantics"
        )
    if existing.guidance != candidate.guidance:
        raise ValueError(
            f"tool alias conflict in generation: {existing.alias} -> incompatible tool guidance"
        )
    if _schema_without_titles(existing.input_schema) != _schema_without_titles(candidate.input_schema):
        raise ValueError(
            f"tool alias conflict in generation: {existing.alias} -> incompatible input schemas"
        )
    if _schema_without_titles(existing.output_schema) != _schema_without_titles(candidate.output_schema):
        raise ValueError(
            f"tool alias conflict in generation: {existing.alias} -> incompatible output schemas"
        )


def _assert_compatible_target_descriptors(
    existing: CapabilityDescriptor,
    candidate: CapabilityDescriptor,
) -> None:
    if existing.execution != candidate.execution or existing.target_kind != candidate.target_kind:
        raise ValueError(
            f"tool alias conflict in generation: {existing.aliases[0]} -> incompatible target semantics"
        )
    if existing.InputModel is None or candidate.InputModel is None:
        raise ValueError(
            f"tool alias conflict in generation: {existing.aliases[0]} -> missing target input model"
        )
    if _schema_without_titles(model_validation_schema(existing.InputModel)) != _schema_without_titles(
        model_validation_schema(candidate.InputModel)
    ):
        raise ValueError(
            f"tool alias conflict in generation: {existing.aliases[0]} -> incompatible input schemas"
        )
    if existing.OutputModel is None or candidate.OutputModel is None:
        raise ValueError(
            f"tool alias conflict in generation: {existing.aliases[0]} -> missing target output model"
        )
    if _schema_without_titles(model_validation_schema(existing.OutputModel)) != _schema_without_titles(
        model_validation_schema(candidate.OutputModel)
    ):
        raise ValueError(
            f"tool alias conflict in generation: {existing.aliases[0]} -> incompatible output schemas"
        )


def _schema_without_titles(value: Any) -> Any:
    if isinstance(value, Mapping):
        return {
            key: _schema_without_titles(item)
            for key, item in value.items()
            if key != "title"
        }
    if isinstance(value, list | tuple):
        return [_schema_without_titles(item) for item in value]
    return value


def _example_from_schema(
    schema: dict[str, Any],
    *,
    root_schema: dict[str, Any] | None = None,
) -> dict[str, Any]:
    root = root_schema or schema
    schema = _resolve_example_schema(schema, root)
    properties = schema.get("properties")
    if not isinstance(properties, dict):
        return {}
    required = set(schema.get("required") or ())
    example: dict[str, Any] = {}
    for name, item in properties.items():
        if name not in required:
            continue
        example[name] = _example_value(
            item if isinstance(item, dict) else {},
            root_schema=root,
        )
    return example


def _example_value(schema: dict[str, Any], *, root_schema: dict[str, Any]) -> Any:
    schema = _resolve_example_schema(schema, root_schema)
    if "const" in schema:
        return schema["const"]
    enum = schema.get("enum")
    if isinstance(enum, list) and enum:
        return enum[0]
    if "default" in schema:
        return schema["default"]
    variants = schema.get("oneOf") or schema.get("anyOf")
    if isinstance(variants, list) and variants:
        return _example_value(
            variants[0] if isinstance(variants[0], dict) else {},
            root_schema=root_schema,
        )
    schema_type = schema.get("type")
    if isinstance(schema_type, list):
        schema_type = next((item for item in schema_type if item != "null"), "null")
    if schema_type == "string":
        return "example"
    if schema_type == "integer":
        return max(1, int(schema.get("minimum") or 1))
    if schema_type == "number":
        return max(1.0, float(schema.get("minimum") or 1.0))
    if schema_type == "boolean":
        return False
    if schema_type == "array":
        return (
            []
            if int(schema.get("minItems") or 0) == 0
            else [
                _example_value(
                    dict(schema.get("items") or {}),
                    root_schema=root_schema,
                )
            ]
        )
    if schema_type == "object" or "properties" in schema:
        return _example_from_schema(schema, root_schema=root_schema)
    return None


def _resolve_example_schema(schema: dict[str, Any], root_schema: dict[str, Any]) -> dict[str, Any]:
    """Resolve the local references emitted by Pydantic's generated schema.

    Examples are generated only after dynamic binding.  At that point nested
    models are represented through ``$defs``/``$ref``; treating a reference as
    an unknown value produced ``None`` for required object fields and made an
    otherwise valid registry generation fail compilation.
    """

    resolved = dict(schema)
    seen: set[str] = set()
    while isinstance(resolved.get("$ref"), str):
        reference = str(resolved["$ref"])
        if reference in seen or not reference.startswith("#/"):
            break
        seen.add(reference)
        target: Any = root_schema
        for raw_part in reference[2:].split("/"):
            part = raw_part.replace("~1", "/").replace("~0", "~")
            if not isinstance(target, dict) or part not in target:
                target = None
                break
            target = target[part]
        if not isinstance(target, dict):
            break
        overlay = {key: value for key, value in resolved.items() if key != "$ref"}
        resolved = {**target, **overlay}
    all_of = resolved.get("allOf")
    if isinstance(all_of, list) and all_of:
        merged = {key: value for key, value in resolved.items() if key != "allOf"}
        for component in all_of:
            if isinstance(component, dict):
                merged.update(_resolve_example_schema(component, root_schema))
        resolved = merged
    return resolved


def _freeze_mapping(value: dict[Any, Any]) -> MappingProxyType:
    return MappingProxyType({key: _deep_freeze(item) for key, item in value.items()})


def _freeze_sequence_mapping(value: dict[str, list[str]]) -> MappingProxyType:
    return MappingProxyType({key: tuple(items) for key, items in value.items()})


def _freeze_descriptor(descriptor: CapabilityDescriptor) -> CapabilityDescriptor:
    return replace(
        descriptor,
        aliases=tuple(descriptor.aliases),
        examples=tuple(_deep_freeze(dict(item)) for item in descriptor.examples),
        mcp_input_schema=_deep_freeze(descriptor.mcp_input_schema),
        mcp_output_schema=_deep_freeze(descriptor.mcp_output_schema),
        metadata=_deep_freeze(descriptor.metadata),
    )


def _freeze_node(node: Any) -> FrozenHydratedCapabilityNode:
    return FrozenHydratedCapabilityNode(
        node_id=str(node.node_id),
        namespace=str(node.namespace),
        scope=str(node.scope),
        kind=str(node.kind),
        module_id=str(node.module_id),
        source=str(node.source),
        target_kind=str(node.target_kind),
        target_id=str(node.target_id),
        target_label=str(node.target_label),
        metadata=_deep_freeze(dict(node.metadata or {})),
        children=tuple(node.children or ()),
        bound_action_keys=tuple(tuple(item) for item in node.bound_action_keys or ()),
        search_record_ids=tuple(node.search_record_ids or ()),
    )


def _freeze_record(
    record: CompiledToolRecord,
    descriptors: dict[str, CapabilityDescriptor],
) -> CompiledToolRecord:
    return replace(
        record,
        binding=replace(
            record.binding,
            descriptor=descriptors[record.descriptor_name],
        ),
    )


def _freeze_subtree(
    subtree: Any,
    *,
    nodes: dict[str, FrozenHydratedCapabilityNode],
    descriptors: dict[str, CapabilityDescriptor],
    bindings: dict[tuple[str, str], BoundCapabilityAction],
) -> FrozenMountedSubtree:
    return FrozenMountedSubtree(
        module_id=str(subtree.module_id),
        admission=subtree.admission,
        nodes=tuple(nodes[str(node.node_id)] for node in subtree.nodes),
        descriptors=tuple(descriptors[str(descriptor.name)] for descriptor in subtree.descriptors),
        bound_actions=tuple(
            bindings[(str(action.canonical_path), str(action.target_id or SINGLETON_TARGET))]
            for action in subtree.bound_actions
        ),
        node_ids=tuple(str(item) for item in subtree.node_ids),
        bound_action_keys=tuple((str(path), str(target)) for path, target in subtree.bound_action_keys),
        search_record_ids=tuple(str(item) for item in subtree.search_record_ids),
    )


def _project_llm_text(
    value: str,
    translations: list[tuple[str, str]],
    *,
    unknown: str = "raise",
) -> str:
    rendered = str(value or "")
    for alias, canonical in translations:
        if canonical not in rendered:
            continue
        rendered = re.sub(
            rf"(?<![A-Za-z0-9_]){re.escape(canonical)}(?![A-Za-z0-9_])",
            alias,
            rendered,
        )
    unresolved = re.search(r"\b(?:op|intro)_[A-Za-z0-9_]+\b", rendered)
    if unresolved is not None:
        if unknown == "preserve":
            return rendered
        if unknown == "redact":
            return re.sub(
                r"\b(?:op|intro)_[A-Za-z0-9_]+\b",
                "[unavailable tool reference]",
                rendered,
            )
        raise ValueError(f"LLM-facing tool text contains unknown canonical path: {unresolved.group(0)}")
    return rendered


def _unambiguous_alias_translations(
    alias_to_canonical: Mapping[str, str],
    *,
    preferred: tuple[str, str] | None = None,
) -> list[tuple[str, str]]:
    aliases_by_canonical: dict[str, list[str]] = {}
    for alias, canonical in alias_to_canonical.items():
        aliases_by_canonical.setdefault(str(canonical), []).append(str(alias))
    translations = [
        (aliases[0], canonical)
        for canonical, aliases in aliases_by_canonical.items()
        if len(aliases) == 1
    ]
    if preferred is not None:
        translations = [item for item in translations if item[1] != preferred[1]]
        translations.append(preferred)
    return sorted(translations, key=lambda item: len(item[1]), reverse=True)


def _project_llm_schema(value: Any, translations: list[tuple[str, str]]) -> Any:
    """Translate internal schema annotations, never validation rules or data."""
    if not isinstance(value, dict):
        return value
    maps = {"properties", "patternProperties", "$defs", "definitions", "dependentSchemas"}
    singles = {"items", "additionalItems", "additionalProperties", "unevaluatedProperties",
               "unevaluatedItems", "contains", "propertyNames", "not", "if", "then", "else", "contentSchema"}
    arrays = {"allOf", "anyOf", "oneOf", "prefixItems"}
    result = {}
    for key, item in value.items():
        if key in {"description", "title"} and isinstance(item, str):
            item = _project_llm_text(item, translations)
        elif key in maps and isinstance(item, dict):
            item = {name: _project_llm_schema(child, translations) for name, child in item.items()}
        elif key in singles:
            item = ([_project_llm_schema(child, translations) for child in item]
                    if isinstance(item, list) else _project_llm_schema(item, translations))
        elif key in arrays and isinstance(item, list):
            item = [_project_llm_schema(child, translations) for child in item]
        elif key == "dependencies" and isinstance(item, dict):
            item = {name: _project_llm_schema(child, translations) for name, child in item.items()}
        result[key] = item
    return result


__all__ = [
    "CompiledToolRecord",
    "FrozenBoundActionIndex",
    "FrozenCapabilityForest",
    "FrozenCapabilityIndex",
    "FrozenCapabilityRegistry",
    "ToolRegistryGeneration",
    "compile_registry_generation",
]
