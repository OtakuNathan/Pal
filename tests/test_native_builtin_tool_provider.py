"""Real builtin plugin tools mounted through the native Portal tool facet."""
from __future__ import annotations

from tests import native_facet_calls as fixture_calls
from importlib import import_module
import json
from pathlib import Path
import subprocess
import sys

import pytest

from pal.checklist.capabilities import ChecklistIntrospectionProvider
from pal.checklist.service import ChecklistService
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution import native_search_rank
from pal.execution import native_tool_facet as facet
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.contracts import CapabilityResult
from pal.execution.native_tool_facet import FacetToolDescriptor, FacetToolHandler
from pal.execution.tool_facade import EmptyToolInput, StructuredToolOutput, ToolGuidance
from pal.execution.tool_registry import compile_registry_generation
from pal.execution.tool_semantics import DIRECT_EXTERNAL_WRITE, DIRECT_NONE
from pal.plugins_builtin.native_tool_support import NativeToolMountError, mount_native_tool_provider
from pal.shared import OPERATION_NAMESPACE, RuntimeStatus, capability_action, capability_node


PROVIDER_MODULE = "pal.plugins_builtin.checklist.native_tools"
CHECKLIST_ALIASES = ["close_checklist", "complete_checklist_step", "read_checklist", "upsert_checklist"]
# The skill actions the native facet can carry today; the candidate writes
# are not idempotent and assimilate needs an event loop. The shipped provider
# withholds inject_skill until the facet delivers context messages.
SKILL_READ_ALIASES = ["inject_skill", "inspect_skill_state", "read_skill", "search_skills"]


def _legacy_generation():
    subtree = compile_provider_subtree(
        ChecklistIntrospectionProvider(service=ChecklistService()),
        module_id="checklist", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
    )
    return compile_registry_generation(generation_id=1, mounted_subtrees={"checklist": subtree})


def _open_facet_root(root: Path) -> dict[str, dict]:
    (root / "config").mkdir(parents=True)
    (root / "config" / "native_tool_providers.json").write_text(
        json.dumps({"modules": [PROVIDER_MODULE]}), encoding="utf-8",
    )
    assert facet.open_tool_facet(str(root)) == 0
    described = json.loads(facet.describe_tool_facet(str(root)))
    return {tool["alias"]: tool for tool in described["tools"]}


def _invoke(root: Path, tool: dict, arguments: dict):
    mode = "indirect" if tool["mode"] == "indirect" else "direct"
    return fixture_calls.invoke_tool_facet(
        str(root), ("turn-1", f"call-{tool['alias']}", tool["alias"], tool["canonical"], json.dumps(arguments), mode, 0, 0, 1),
    )


def test_facet_tools_are_the_legacy_compiled_checklist_surface(tmp_path):
    legacy = _legacy_generation()
    registered: dict[str, tuple[FacetToolDescriptor, FacetToolHandler]] = {}
    policies: list = []
    session = import_module(PROVIDER_MODULE).register_native_tools(
        lambda descriptor, handler: registered.__setitem__(descriptor.alias, (descriptor, handler)), tmp_path, policies.append,
    )

    expected = {**legacy.direct_aliases, **legacy.indirect_aliases}
    assert sorted(registered) == sorted(expected) == CHECKLIST_ALIASES
    assert sorted(session.search_records) == CHECKLIST_ALIASES
    for alias, (descriptor, _handler) in registered.items():
        record = expected[alias]
        assert descriptor.canonical == record.canonical_path == f"op_checklist_{ {'close_checklist': 'clear', 'complete_checklist_step': 'check', 'read_checklist': 'show', 'upsert_checklist': 'upsert'}[alias] }"
        assert descriptor.mode == record.execution.invocation_mode.value
        assert descriptor.output_schema == record.output_schema
        assert json.loads(json.dumps(descriptor.input_schema)) == json.loads(json.dumps(record.input_schema))
        if alias in legacy.direct_aliases:
            assert descriptor.provider_schema == legacy.provider_specs[alias]["function"]["input_schema"]
            assert "title" in descriptor.input_schema and "title" not in descriptor.provider_schema
        assert descriptor.description == record.compiled_description
        assert descriptor.domain == legacy.search_records[alias]["domain"] == "checklist"
        assert descriptor.namespace == legacy.search_records[alias]["namespace"]
        assert descriptor.family == legacy.search_records[alias]["family"]
        assert descriptor.module_id == legacy.search_records[alias]["module_id"]
        assert descriptor.summary == record.guidance.purpose
        assert descriptor.provider_id == record.source == "builtin:checklist"
        assert not descriptor.requires_approval
    assert {alias for alias, (descriptor, _h) in registered.items() if descriptor.mode == "direct"} == {
        "upsert_checklist", "complete_checklist_step", "close_checklist",
    }
    # The admitted provider installs a fail-closed approval policy.
    assert len(policies) == 1 and policies[0](registered["upsert_checklist"][0], {}, {}) is False
    session.close()
    session.close()


def test_facet_publishes_the_legacy_rank_manifest(tmp_path):
    legacy = _legacy_generation()
    _open_facet_root(tmp_path)
    described = json.loads(facet.describe_tool_facet(str(tmp_path)))

    generation, policy, records = described["search_rank"]
    assert generation == described["generation"] == 1
    assert [row[0] for row in records] == CHECKLIST_ALIASES
    # The wire form is exactly what the native rank binding is constructed
    # with in the legacy runtime.
    expected = (
        legacy.generation_id, native_search_rank._POLICY,
        tuple(native_search_rank._record(alias, legacy.search_records[alias]) for alias in sorted(legacy.search_records)),
    )
    assert described["search_rank"] == json.loads(json.dumps(expected))
    assert policy == json.loads(json.dumps(native_search_rank._POLICY))

    read_row = next(row for row in records if row[0] == "read_checklist")
    assert read_row[1] == "read_checklist" and read_row[2] == "checklist"
    assert "progress" in read_row[6] and "checklist" in read_row[6]
    upsert_row = next(row for row in records if row[0] == "upsert_checklist")
    assert "create" in upsert_row[6] and "upsert" in upsert_row[4]
    assert facet.close_tool_facet(str(tmp_path)) == 0


def test_search_records_for_unregistered_tools_refuse_the_facet(tmp_path, monkeypatch):
    (tmp_path / "ghost_tool_provider.py").write_text(
        "from pal.execution.native_tool_facet import FacetToolSession\n"
        "PAL_TOOL_FACET_API = 2\ndef register_native_tools(register, runtime_root, set_approval_policy):\n"
        "    return FacetToolSession(search_records={'ghost': {'domain': 'x', 'purpose': 'p'}})\n",
        encoding="utf-8",
    )
    monkeypatch.syspath_prepend(str(tmp_path))
    monkeypatch.delitem(sys.modules, "ghost_tool_provider", raising=False)
    (tmp_path / "config").mkdir()
    (tmp_path / "config" / "native_tool_providers.json").write_text(
        json.dumps({"modules": ["ghost_tool_provider"]}), encoding="utf-8",
    )
    assert facet.open_tool_facet(str(tmp_path)) == 1
    assert json.loads(facet.describe_tool_facet(str(tmp_path)))["ok"] is False


def test_real_checklist_service_runs_through_the_facet_session(tmp_path):
    tools = _open_facet_root(tmp_path)
    assert sorted(tools) == CHECKLIST_ALIASES

    upsert = _invoke(tmp_path, tools["upsert_checklist"], {"plan": [{"step": "alpha"}, {"step": "beta"}]})
    assert upsert[0:3] == (True, True, "ok")
    assert upsert[3].startswith("Checklist upserted:")
    assert upsert[5] == "builtin:checklist" and upsert[11] is None
    assert json.loads(upsert[4])["total"] == 2

    checked = _invoke(tmp_path, tools["complete_checklist_step"], {"step": "alpha"})
    assert checked[1] is True and checked[3].startswith("Checklist step checked:")

    shown = _invoke(tmp_path, tools["read_checklist"], {})
    assert shown[1] is True and shown[3].startswith("Checklist snapshot:")
    assert "alpha" in shown[3] and "beta" in shown[3]

    closed = _invoke(tmp_path, tools["close_checklist"], {})
    assert closed[3].startswith("Checklist cleared:")
    assert _invoke(tmp_path, tools["read_checklist"], {})[3] == "No active checklist."

    assert facet.close_tool_facet(str(tmp_path)) == 0
    assert json.loads(facet.describe_tool_facet(str(tmp_path)))["ok"] is False


def test_invalid_arguments_and_unknown_tools_are_typed_rejections(tmp_path):
    tools = _open_facet_root(tmp_path)
    rejected = _invoke(tmp_path, tools["upsert_checklist"], {"plan": []})
    assert rejected[0:3] == (True, False, "error")
    assert rejected[13] == ("rejected", "not_started", "correct_input")
    assert rejected[3].startswith("Invalid arguments for upsert_checklist:")
    assert json.loads(rejected[4]) == {"error": {"code": "invalid_arguments", "retry": "correct_input"}}
    # The rejected call changed nothing.
    assert _invoke(tmp_path, tools["read_checklist"], {})[3] == "No active checklist."
    mismatched = fixture_calls.invoke_tool_facet(
        str(tmp_path), ("turn-1", "call-x", "upsert_checklist", "op_checklist_clear", "{}", "direct", 0, 0, 1),
    )
    assert mismatched == ("unknown_tool", "python.tool_facet", "upsert_checklist")
    assert facet.close_tool_facet(str(tmp_path)) == 0


def _guidance() -> ToolGuidance:
    return ToolGuidance(purpose="purpose", use_when="use", do_not_use_when="not")


@capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="test:native", target_kind="module")
class _AsyncProvider:
    module_id = "test"

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="slow",
        guidance=_guidance(), InputModel=EmptyToolInput, OutputModel=StructuredToolOutput,
        aliases=("slow_tool",), execution=DIRECT_NONE(is_parallel_safe=False),
    )
    async def slow(self, call):
        raise AssertionError("must not run")


@capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="test:native", target_kind="module")
class _ExternalProvider:
    module_id = "test"

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="send",
        guidance=_guidance(), InputModel=EmptyToolInput, OutputModel=StructuredToolOutput,
        aliases=("send_tool",), execution=DIRECT_EXTERNAL_WRITE(is_parallel_safe=False),
    )
    def send(self, call):
        return CapabilityResult(status=RuntimeStatus.OK, llm_text="sent")


@capability_node(
    namespace=OPERATION_NAMESPACE, scope="module", kind="thing", source="test:native", target_kind="thing",
    path_module_id="test", iterable_resolver="things", target_id_resolver="thing_id", target_label_resolver="thing_id",
)
class _TargetedProvider:
    module_id = "test"

    def things(self):
        return [{"thing_id": "one"}]

    def thing_id(self, item):
        return item["thing_id"]

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="poke",
        guidance=_guidance(), InputModel=EmptyToolInput, OutputModel=StructuredToolOutput,
        aliases=("poke_thing",), execution=DIRECT_NONE(is_parallel_safe=False),
    )
    def poke(self, call):
        return CapabilityResult(status=RuntimeStatus.OK, llm_text="poked")


@capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="test:native", target_kind="module")
class _EmptyProvider:
    module_id = "test"


@pytest.mark.parametrize(
    "provider, refusal",
    [
        (_AsyncProvider(), "asynchronous actions are not mountable: slow_tool"),
        (_ExternalProvider(), "send_tool: a non-idempotent external_write needs delivery custody"),
        (_TargetedProvider(), "targeted capabilities are not mountable"),
        (_EmptyProvider(), "declares no mountable tool actions"),
    ],
)
def test_unsettled_providers_are_refused_before_anything_is_registered(provider, refusal):
    registered: list[FacetToolDescriptor] = []
    with pytest.raises(NativeToolMountError, match=refusal):
        mount_native_tool_provider(
            lambda descriptor, _handler: registered.append(descriptor),
            provider, module_id="test", lifecycle_scope="runtime", detachable=False,
        )
    assert registered == []


@capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="test:native", target_kind="module")
class _MixedProvider:
    """One mountable action beside one asynchronous and one external action."""

    module_id = "test"

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="look",
        guidance=_guidance(), InputModel=EmptyToolInput, OutputModel=StructuredToolOutput,
        aliases=("look_tool",), execution=DIRECT_NONE(is_parallel_safe=False),
    )
    def look(self, call):
        return CapabilityResult(status=RuntimeStatus.OK, llm_text="looked")

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="slow",
        guidance=_guidance(), InputModel=EmptyToolInput, OutputModel=StructuredToolOutput,
        aliases=("slow_tool",), execution=DIRECT_NONE(is_parallel_safe=False),
    )
    async def slow(self, call):
        raise AssertionError("must not run")

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="send",
        guidance=_guidance(), InputModel=EmptyToolInput, OutputModel=StructuredToolOutput,
        aliases=("send_tool",), execution=DIRECT_EXTERNAL_WRITE(is_parallel_safe=False),
    )
    def send(self, call):
        raise AssertionError("must not run")


def test_named_actions_publish_the_declared_subset_and_nothing_else():
    registered: dict[str, FacetToolHandler] = {}
    session = mount_native_tool_provider(
        lambda descriptor, handler: registered.__setitem__(descriptor.alias, handler),
        _MixedProvider(), module_id="test", lifecycle_scope="runtime", detachable=False,
        actions=("look_tool", "look_tool"),
    )
    assert sorted(registered) == sorted(session.search_records) == ["look_tool"]
    outcome = registered["look_tool"]({}, {})
    assert outcome.ok is True and outcome.content == "looked" and outcome.provider_id == "test:native"


@pytest.mark.parametrize(
    "actions, refusal",
    [
        (("look_tool", "missing_tool"), "declares no tool actions missing_tool"),
        (("slow_tool",), "asynchronous actions are not mountable: slow_tool"),
        (("send_tool",), "send_tool: a non-idempotent external_write needs delivery custody"),
        ((), "declares no mountable tool actions"),
    ],
)
def test_a_named_action_that_cannot_be_mounted_refuses_the_whole_provider(actions, refusal):
    registered: list[FacetToolDescriptor] = []
    with pytest.raises(NativeToolMountError, match=refusal):
        mount_native_tool_provider(
            lambda descriptor, _handler: registered.append(descriptor),
            _MixedProvider(), module_id="test", lifecycle_scope="runtime", detachable=False, actions=actions,
        )
    assert registered == []


def test_skill_read_actions_are_the_legacy_compiled_surface(tmp_path):
    from pal.skill import SkillService
    from pal.skill.capabilities import SkillIntrospectionProvider
    from pal.skill.repository import ReadOnlySkillRepository

    provider = SkillIntrospectionProvider(service=SkillService(repository=ReadOnlySkillRepository(), runtime_root=tmp_path))
    # Without a named selection the provider is refused as a whole: assimilate needs an event loop.
    with pytest.raises(NativeToolMountError, match="asynchronous actions are not mountable: prepare_skill_candidate"):
        mount_native_tool_provider(
            lambda descriptor, _handler: None, provider, module_id="skill",
            lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
        )
    legacy = compile_registry_generation(generation_id=1, mounted_subtrees={"skill": compile_provider_subtree(
        provider, module_id="skill", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
    )})
    registered: dict[str, tuple[FacetToolDescriptor, FacetToolHandler]] = {}
    session = mount_native_tool_provider(
        lambda descriptor, handler: registered.__setitem__(descriptor.alias, (descriptor, handler)),
        provider, module_id="skill", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
        actions=SKILL_READ_ALIASES,
    )
    assert sorted(registered) == sorted(session.search_records) == SKILL_READ_ALIASES
    expected = {**legacy.direct_aliases, **legacy.indirect_aliases}
    assert not {"prepare_skill_candidate", "commit_skill_candidate", "update_skill"} & registered.keys()
    for alias, (descriptor, _handler) in registered.items():
        record = expected[alias]
        assert descriptor.canonical == record.canonical_path
        assert descriptor.mode == record.execution.invocation_mode.value
        assert json.loads(json.dumps(descriptor.input_schema)) == json.loads(json.dumps(record.input_schema))
        assert descriptor.description == record.compiled_description
        assert descriptor.domain == legacy.search_records[alias]["domain"] == "skill"
        assert descriptor.summary == record.guidance.purpose
        assert descriptor.provider_id == record.source == "builtin:skill"


@pytest.mark.parametrize("invalid", ["directory", "dangling", "string_boolean"])
def test_invalid_provider_manifest_never_becomes_an_empty_or_expanded_surface(tmp_path, invalid):
    path = tmp_path / "config/native_tool_providers.json"
    path.parent.mkdir()
    if invalid == "directory":
        path.mkdir()
    elif invalid == "dangling":
        path.symlink_to("missing.json")
    else:
        path.write_text('{"expose_discovery_builtins":"false"}', encoding="utf-8")
    assert facet.open_tool_facet(str(tmp_path)) == 1
    assert json.loads(facet.describe_tool_facet(str(tmp_path)))["ok"] is False


@pytest.mark.parametrize("reverse", [False, True])
def test_registration_scope_and_approval_are_provider_local(tmp_path, monkeypatch, reverse):
    from types import ModuleType

    calls = []
    callbacks = {}
    policies = {"deny": False, "absent": None, "truthy": "no", "allow": True}

    def provider(name, decision):
        module = ModuleType(name)

        def mount(register, root, set_policy):
            descriptor = FacetToolDescriptor(name, name, name, {"type": "object"}, is_parallel_safe=False, requires_approval=True)

            def invoke(args, context):
                calls.append((name, args))
                return facet.FacetToolOutcome(True, "approved")

            def policy(desc, args, context):
                args["nested"].clear()
                return decision

            register(descriptor, invoke)
            if decision is not None:
                set_policy(policy)
            callbacks[name] = (register, set_policy, descriptor, invoke)

        module.PAL_TOOL_FACET_API = 2
        module.register_native_tools = mount
        return module

    for name, decision in policies.items():
        monkeypatch.setitem(sys.modules, name, provider(name, decision))
    modules = list(policies)
    if reverse:
        modules.reverse()
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": modules}))
    root = str(tmp_path)
    assert facet.open_tool_facet(root) == 0
    try:
        register, set_policy, descriptor, invoke = callbacks["absent"]
        with pytest.raises(RuntimeError):
            register(descriptor, invoke)
        with pytest.raises(RuntimeError):
            set_policy(lambda *_: True)
        for name in modules:
            reply = fixture_calls.invoke_tool_facet(root, ("turn", name, name, name, '{"nested":[1]}', "direct", 0, 0, 1))
            if name == "allow":
                assert reply[1]
            else:
                assert reply == ("policy_denied", "python.plugin", name)
        assert calls == [("allow", {"nested": [1]})]
    finally:
        facet.close_tool_facet(root)


def test_foreign_search_record_rolls_back_both_mounts(tmp_path, monkeypatch):
    from types import ModuleType

    closed = []
    first = ModuleType("first_mount")
    second = ModuleType("second_mount")

    def mount(register, root, set_policy):
        register(FacetToolDescriptor("one", "one", "one", {}, is_parallel_safe=False), lambda *_: None)
        return lambda: closed.append("first")

    first.PAL_TOOL_FACET_API = 2
    first.register_native_tools = mount
    second.PAL_TOOL_FACET_API = 2
    second.register_native_tools = lambda *_: facet.FacetToolSession(lambda: closed.append("second"), {"one": {}})
    for module in (first, second):
        monkeypatch.setitem(sys.modules, module.__name__, module)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": ["first_mount", "second_mount"]}))
    assert facet.open_tool_facet(str(tmp_path)) == 1
    assert closed == ["second", "first"]
    assert not json.loads(facet.describe_tool_facet(str(tmp_path)))["ok"]


def test_resident_memory_contract_excludes_role_roots_and_legacy_execution(tmp_path):
    root = str(tmp_path)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({
        "modules": ["pal.plugins_builtin.memory.native_tools"],
    }))
    (tmp_path / "role_pack.json").write_text("{}")
    assert facet.open_tool_facet(root) == 1
    (tmp_path / "role_pack.json").unlink()
    assert facet.open_tool_facet(root) == 0
    try:
        tool, = json.loads(facet.describe_tool_facet(root))["tools"]
        assert tool["resident_recall"] and tool["canonical"] == "op_memory_recall"
        result = fixture_calls.invoke_tool_facet(root, ("turn", "call", tool["alias"], tool["canonical"], "{}", "direct", 0, 0, 1))
        assert result[:2] == ("handler_error", "builtin:memory")
        assert "resident provider binding" in result[2]
    finally:
        facet.close_tool_facet(root)


def test_memory_registration_and_review_do_not_import_legacy_owners(tmp_path):
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({
        "modules": ["pal.plugins_builtin.memory.native_tools", "pal.plugins_builtin.memory.native_mutations"],
    }))
    script = """
from importlib import import_module
import json, sys
sys.path.insert(0, sys.argv[1])
from pal.execution import native_tool_facet as facet
from pal.plugins.l3 import native_review_facade

root = sys.argv[2]
assert facet.open_tool_facet(root) == 0
try:
    tools = json.loads(facet.describe_tool_facet(root))["tools"]
    assert {tool["alias"] for tool in tools} == {"recall_memory", "remember_memory", "update_memory", "forget_memory"}
    assert "pal.execution.memory_tool_models" in sys.modules
    for module in ("pal.execution.generated_tool_models", "pal.memory.capabilities", "pal.memory.service",
                   "pal.memory.review", "pal.control.service", "pal.skill.tool_models"):
        assert module not in sys.modules, module
finally:
    assert facet.close_tool_facet(root) == 0
"""
    subprocess.run([sys.executable, "-I", "-c", script, str(Path(__file__).resolve().parents[1] / "python"),
                    str(tmp_path)], check=True, timeout=30)


def test_memory_declarations_share_schemas_but_never_call_legacy_mutations():
    from pal.execution import generated_tool_models, memory_tool_models
    from pal.memory import MemoryIntrospectionProvider
    from pal.plugins_builtin.memory.native_mutations import _MutationDeclaration

    for resident, legacy in (
        (_MutationDeclaration.write, MemoryIntrospectionProvider.write),
        (_MutationDeclaration.update, MemoryIntrospectionProvider.update),
        (_MutationDeclaration.delete, MemoryIntrospectionProvider.delete),
    ):
        assert resident is not legacy
        assert resident.__capability_action_blueprints__ == legacy.__capability_action_blueprints__
        with pytest.raises(RuntimeError, match="resident provider binding"):
            resident(_MutationDeclaration(), object())
    assert (generated_tool_models.MemoryCapabilitiesMemoryIntrospectionProviderWriteInput
            is memory_tool_models.MemoryCapabilitiesMemoryIntrospectionProviderWriteInput)


def test_unowned_provider_cannot_republish_builtin_guidance(tmp_path, monkeypatch):
    (tmp_path / "guide_proxy.py").write_text(
        "from pal.plugins_builtin.checklist.native_tools import register_native_tools\n",
        encoding="utf-8",
    )
    monkeypatch.syspath_prepend(str(tmp_path))
    monkeypatch.delitem(sys.modules, "guide_proxy", raising=False)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": ["guide_proxy"]}))
    assert facet.open_tool_facet(str(tmp_path)) == 1
    assert json.loads(facet.describe_tool_facet(str(tmp_path)))["ok"] is False


@pytest.mark.parametrize("invalid", [{"priority": True}, {"priority": 101}, {"text": "x" * 16385}, {"title": "x\0y"}])
def test_invalid_guidance_rolls_back_the_provider(tmp_path, monkeypatch, invalid):
    from dataclasses import replace

    # A prior plugin reload can retire the module imported at collection time.
    checklist_native_tools = import_module(PROVIDER_MODULE)
    register = checklist_native_tools.register_native_tools
    closed = []

    def broken(*args):
        session = register(*args)
        guide = replace(session.developer_guides[0], **invalid)
        return replace(session, developer_guides=(guide,), close=lambda: closed.append(True))

    monkeypatch.setattr(checklist_native_tools, "register_native_tools", broken)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [PROVIDER_MODULE]}))
    assert facet.open_tool_facet(str(tmp_path)) == 1
    assert closed == [True]
    assert json.loads(facet.describe_tool_facet(str(tmp_path)))["ok"] is False
