from __future__ import annotations
from tests.core_factory import build_core

import json
from typing import Literal

import pytest
from jsonschema import Draft202012Validator
from pydantic import Field

from tests.legacy_host.runtime import PalCore
from pal.execution import register_with_core
from pal.execution.tool_facade import EmptyToolInput, EmptyToolOutput, StrictToolModel, ToolGuidance
from pal.execution.tool_presentation import compact_input_contract
from pal.shared.tool_protocol import new_tool_call
from tests.capability_fixture import mount_test_capability


@pytest.fixture
def runtime():
    core = build_core()
    register_with_core(core.context)
    core.publish_module_capabilities("execution")
    yield core.context.execution_runtime
    core.context.execution_runtime.shutdown()


def test_word_search_distinguishes_install_and_uninstall_and_splits_alias(runtime):
    for alias, purpose in (("install_package", "Install package dependencies"), ("uninstall_plugin", "Uninstall plugin")):
        mount_test_capability(runtime, alias=alias, canonical_path=f"op_test_{alias}",
                              InputModel=EmptyToolInput, OutputModel=EmptyToolOutput,
                              handler=lambda _: {}, guidance=ToolGuidance(
                                  failure_next_steps="Inspect the failure before retrying.",
                                  purpose=purpose, use_when=purpose, do_not_use_when="unrelated task",
                                  search_objects=("dependency", "dependencies")))
    for query in ("install", "install dependencies", "install_package"):
        result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": query}))
        assert result.ok
        aliases = [hit["alias"] for hit in result.structured["hits"]]
        assert aliases[0] == "install_package"
        assert "uninstall_plugin" not in aliases
    result = runtime.execute_tool(new_tool_call(name="search_tools", args={}))
    assert result.structured["top_k"] == 3
    assert result.structured["hits"] == []
    assert "plugin" in result.structured["available_domains"]
    assert "file" in result.structured["available_domains"]


def test_generic_word_hits_do_not_substitute_for_missing_domain(runtime):
    for alias in ("inspect_browser_status", "inspect_proactive_status"):
        mount_test_capability(runtime, alias=alias, canonical_path=f"op_test_{alias}",
            InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, handler=lambda _: {},
            guidance=ToolGuidance(purpose="Inspect service status", use_when="Read service status", do_not_use_when="Other tasks", failure_next_steps="Inspect the failure before retrying."))
    result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "git status"}))
    assert result.ok
    assert result.structured["hits"] == []
    assert "search_tools" in result.llm_text and "domain" in result.llm_text
    directory = runtime.execute_tool(new_tool_call(name="search_tools", args={"domain": "browser"}))
    assert directory.ok
    assert "inspect_browser_status" in directory.llm_text
    precise = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "inspect_browser_status"}))
    assert not precise.structured["hits"][0].get("weak_match")


def test_call_tool_search_does_not_advertise_wrapper_retry_or_effect(runtime):
    result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "call_tool"}))
    execution = result.structured["hits"][0]["execution"]
    assert execution["inherits"] == "target_alias"
    assert "effect_kind" not in execution
    assert "retry_policy" not in execution
    assert "idempotency" not in execution


def test_all_query_words_match_without_alias_prefix_fallback(runtime):
    for alias, purpose in (
        ("browser_repair", "Repair a browser session"),
        ("inspect_browser_engine", "Inspect the browser RE engine"),
    ):
        mount_test_capability(runtime, alias=alias, canonical_path=f"op_test_{alias}",
            InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, handler=lambda _: {},
            guidance=ToolGuidance(purpose=purpose, use_when=purpose, do_not_use_when="Other tasks",
                failure_next_steps="Inspect the failure before retrying.",
                search_objects=("re",) if alias == "inspect_browser_engine" else ()))

    for query in ("browser_re", "browser re", "re browser", "browser re re"):
        result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": query}))
        assert result.ok
        assert [hit["alias"] for hit in result.structured["hits"]] == ["inspect_browser_engine"]

    broad = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "browser_re", "top_k": 5}))
    scores = {hit["alias"]: hit["score"] for hit in broad.structured["hits"]}
    assert "browser_repair" not in scores
    exact = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "browser_repair"}))
    assert [hit["alias"] for hit in exact.structured["hits"]] == ["browser_repair"]


@pytest.mark.parametrize("action", ["search", "find"])
def test_missing_web_domain_excludes_unrelated_search_matches(runtime, action):
    mount_test_capability(runtime, alias=f"{action}_lsp_symbols", canonical_path=f"op_test_{action}_lsp_symbols",
        InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, handler=lambda _: {},
        guidance=ToolGuidance(purpose=f"{action.title()} workspace symbols", use_when="Locate symbols", do_not_use_when="Other tasks", failure_next_steps="Inspect the failure before retrying."))
    missing = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": f"web {action}"}))
    assert missing.ok
    assert missing.structured["hits"] == []

    mount_test_capability(runtime, alias=f"{action}_web", canonical_path=f"op_test_{action}_web",
        InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, handler=lambda _: {},
        guidance=ToolGuidance(purpose=f"{action.title()} the public web", use_when="Research online", do_not_use_when="Local code", failure_next_steps="Inspect the failure before retrying."))
    for query in (f"web {action}", f"{action} web"):
        found = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": query, "top_k": 5}))
        assert found.ok
        assert found.structured["hits"][0]["alias"] == f"{action}_web"
        assert not found.structured["hits"][0].get("weak_match")
        scores = {hit["alias"]: hit["score"] for hit in found.structured["hits"]}
        assert f"{action}_lsp_symbols" not in scores


def test_discovery_exposes_plugin_reattach_and_provider_install():
    from types import SimpleNamespace
    from pal.plugins.capabilities import register_with_core as register_plugins

    calls = []
    def reattach(name):
        calls.append(name)
        return {"status": "ok", "plugin_id": name, "enabled": True, "attached": True}

    core = build_core()
    register_with_core(core.context)
    register_plugins(core.context, SimpleNamespace(reattach=reattach))
    for module in ("execution", "plugins"):
        core.publish_module_capabilities(module)
    runtime = core.context.execution_runtime
    try:
        for query, expected in (("reload plugin", "manage_plugin"), ("install provider", "install_package")):
            result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": query}))
            hit = result.structured["hits"][0]
            assert hit["alias"] == expected
            assert hit["input_contract"]
        result = runtime.execute_tool(new_tool_call(name="call_tool", args={'name': 'manage_plugin', 'args': {'name': 'lsp', 'operation': 'reload'}}))
        assert result.ok
        assert calls == ["lsp"]
    finally:
        runtime.shutdown()


class _Target(StrictToolModel):
    title: Literal["primary", "secondary"]
    count: int = Field(1, ge=1, le=3, description="Number of samples, inclusive range 1–3.")


class _InspectInput(StrictToolModel):
    target: _Target


def test_search_hit_supports_first_call_without_read_tool(runtime):
    seen = []
    mount_test_capability(runtime, alias="inspect_samples", canonical_path="op_test_inspect_samples",
                          InputModel=_InspectInput, OutputModel=EmptyToolOutput,
                          handler=lambda value: seen.append(value.model_dump()) or {},
                          examples=({"target": {"title": "primary"}},),
                          guidance=ToolGuidance(purpose="Inspect samples", use_when="Target is known; preparation is internal.",
                                                failure_next_steps="Inspect the failure before retrying.",
                                                do_not_use_when="No target is known."))
    result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "inspect samples"}))
    hit = json.loads(result.llm_text)["hits"][0]
    assert hit["alias"] == "inspect_samples"
    assert hit["invocation_mode"] == "indirect"
    assert "preparation is internal" in hit["use_when"]
    assert hit["do_not_use_when"] == "No target is known."
    assert hit["execution"]["retry_policy"] == "automatic"
    assert "input_shape" not in hit and "search_text" not in hit
    assert "input_shape" in result.structured["hits"][0]
    schema = hit["input_contract"]
    nested = schema["$defs"]["_Target"]
    arguments = {"target": {"title": nested["properties"]["title"]["enum"][0],
                            "count": nested["properties"]["count"]["default"]}}
    Draft202012Validator(schema).validate(arguments)
    called = runtime.execute_tool(new_tool_call(name="call_tool", args={"name": hit["alias"], "args": arguments}))
    assert called.ok
    assert seen == [arguments]
    invalid = {"target": {"title": "primary", "count": 4}}
    assert not Draft202012Validator(schema).is_valid(invalid)
    rejected = runtime.execute_tool(new_tool_call(name="call_tool", args={"name": hit["alias"], "args": invalid}))
    assert not rejected.ok
    assert seen == [arguments]


def test_compaction_preserves_data_named_title_and_mcp_validation_rules():
    from tests.test_mcp_tool_schema_validation import MCP_SCHEMA

    schema = {**MCP_SCHEMA, "title": "Root", "default": {"title": "keep"}}
    compact = compact_input_contract(schema)
    assert "title" not in compact
    assert compact["default"] == {"title": "keep"}
    assert compact["$defs"] == schema["$defs"]
    for value in (
        {"kind": "job", "mode": "fast", "config": {"count": 1, "tags": ["a"]}, "choice": "ok"},
        {"kind": "job", "mode": "wrong", "config": {"count": 1, "tags": ["a"]}, "choice": "ok"},
    ):
        assert Draft202012Validator(compact).is_valid(value) == Draft202012Validator(schema).is_valid(value)
    data = {"type": "object", "properties": {"title": {"type": "object", "default": {"title": "data"}}}}
    assert compact_input_contract(data) == data


def test_task_words_preserve_forms_without_promoting_next_tool_hints(runtime):
    from pal.execution.discovery_terms import tool_search_terms

    assert tool_search_terms("find controls") == ("find", "controls")
    assert tool_search_terms("prepare dependencies") == ("prepare", "dependencies")
    assert "install" not in tool_search_terms("uninstall")
    mount_test_capability(runtime, alias="find_control", canonical_path="op_test_find_control",
                          InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, handler=lambda _: {},
                          guidance=ToolGuidance(purpose="Find a control", use_when="Locating controls",
                                                failure_next_steps="Inspect the failure before retrying.",
                                                do_not_use_when="No controls needed"))
    args = {"query": "find controls"}
    assert runtime._search_keywords(runtime.registry_generation, args)["hits"] == []
    result = runtime.execute_tool(new_tool_call(name="search_tools", args=args))
    assert [hit["alias"] for hit in result.structured["hits"]] == ["find_control"]
    assert result.structured["hits"][0]["unmatched_terms"] == []


def test_specific_task_words_rank_above_partial_matches(runtime):
    result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "read file", "top_k": 5}))
    aliases = [hit["alias"] for hit in result.structured["hits"]]
    assert aliases[0] == "read_file"
    assert "man_tool" not in aliases


def test_exact_search_does_not_report_weaker_matches_as_truncation(runtime):
    precise = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "read file", "facets": True}))
    assert precise.ok
    assert [hit['alias'] for hit in precise.structured['hits']] == ['read_file']
    assert precise.structured['truncated'] is False
    assert 'usage_hint' not in precise.structured
    broad = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "read file", "top_k": 1}))
    assert broad.structured['truncated'] is False
    assert broad.structured['omitted_weaker_count'] == 0


def test_lsp_symbol_search_requires_action_and_object(tmp_path):
    from pal.lsp import build_lsp_plugin

    core = build_core()
    register_with_core(core.context)
    build_lsp_plugin(runtime_root=tmp_path).register_with_core(core.context)
    for module in ("execution", "lsp"):
        core.publish_module_capabilities(module)
    runtime = core.context.execution_runtime
    try:
        result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "find symbols", "top_k": 5}))
        aliases = {hit["alias"] for hit in result.structured["hits"]}
        assert "list_lsp_document_symbols" not in aliases
        result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": "search symbols"}))
        assert "search_lsp_workspace_symbols" in {hit["alias"] for hit in result.structured["hits"]}
    finally:
        runtime.shutdown()


def test_generated_examples_remain_validated_but_are_hidden_from_model(runtime):
    # Real built-in hydration generates a schema-valid but useless no-op edit.
    record = runtime.registry_generation.record_for_alias('edit_file')
    assert record.binding.descriptor.examples
    for example in record.binding.descriptor.examples:
        record.binding.descriptor.InputModel.model_validate(example, strict=True)
    assert record.example is None
    assert 'Valid example:' not in record.compiled_description
    result = runtime.execute_tool(new_tool_call(name='man_tool', args={'name': 'edit_file'}))
    assert result.ok
    assert 'Valid example:' not in result.llm_text
    assert result.structured.get('example') is None


def test_authored_examples_are_still_visible(runtime):
    mount_test_capability(runtime, alias='inspect_samples', canonical_path='op_test_inspect_samples',
                          InputModel=_InspectInput, OutputModel=EmptyToolOutput,
                          handler=lambda _: {}, examples=({'target': {'title': 'primary'}},))
    record = runtime.registry_generation.record_for_alias('inspect_samples')
    assert record.example == {'target': {'title': 'primary'}}
    result = runtime.execute_tool(new_tool_call(name='man_tool', args={'name': 'inspect_samples'}))
    assert result.ok
    assert 'Valid example:' in result.llm_text
    assert 'primary' in result.llm_text


def test_alias_words_converge_without_description_contamination(runtime):
    for alias, purpose, when in (
        ('remember_memory', 'Store a durable fact.', 'Saving a preference.'),
        ('inspect_memory_state', 'Show the active memory provider.', 'Remember memory before changing providers.'),
        ('unrelated_helper', 'Inspect a helper.', 'remember memory'),
    ):
        mount_test_capability(runtime, alias=alias, canonical_path=f'op_test_{alias}',
                              InputModel=EmptyToolInput, OutputModel=EmptyToolOutput,
                              handler=lambda _: {}, guidance=ToolGuidance(
                                  failure_next_steps="Inspect the failure before retrying.",
                                  purpose=purpose, use_when=when, do_not_use_when='Unrelated work.'))
    for query in ('remember_memory', 'remember memory', 'memory remember'):
        result = runtime.execute_tool(new_tool_call(name='search_tools', args={'query': query}))
        assert [hit['alias'] for hit in result.structured['hits']] == ['remember_memory']
    broad = runtime.execute_tool(new_tool_call(name='search_tools', args={'query': 'remember memory', 'top_k': 5}))
    aliases = [hit['alias'] for hit in broad.structured['hits']]
    assert 'inspect_memory_state' not in aliases
    assert 'unrelated_helper' not in aliases


def test_domain_partial_alias_and_declared_object_form(tmp_path):
    from pal.lsp import build_lsp_plugin
    core = build_core()
    register_with_core(core.context)
    build_lsp_plugin(runtime_root=tmp_path).register_with_core(core.context)
    for module in ('execution', 'lsp'):
        core.publish_module_capabilities(module)
    runtime = core.context.execution_runtime
    try:
        def hits(query):
            return [item['alias'] for item in runtime.execute_tool(
                new_tool_call(name='search_tools', args={'query': query})).structured['hits']]
        assert set(hits('lsp prepare')) == {'prepare_lsp_workspace'}
        assert hits('workspace prepare lsp') == ['prepare_lsp_workspace']
        assert hits('lsp callers') == ['find_lsp_calls']
        assert hits('find_lsp_calls') == ['find_lsp_calls']
    finally:
        runtime.shutdown()


def test_inventory_is_compact_but_exact_schema_remains_available(runtime):
    result = runtime.execute_tool(new_tool_call(name='search_tools', args={'domain': 'file'}))
    assert result.ok
    compact, _ = json.JSONDecoder().raw_decode(result.llm_text)
    assert compact['directory']['tools']
    for tool in compact['directory']['tools']:
        assert {'alias', 'purpose'} <= set(tool) <= {'alias', 'purpose', 'purpose_truncated'}
    full = runtime.execute_tool(new_tool_call(name='man_tool', args={'name': 'read_file'}))
    assert full.ok
    assert 'file_path' in full.llm_text
    assert 'input_schema' not in compact['directory']


def test_model_list_contains_selection_capabilities_without_credentials():
    from types import SimpleNamespace
    from pal.llm.capabilities import LLMIntrospectionProvider
    from pal.llm.runtime import LLMModelCatalogueSnapshot
    from pal.shared import IntrospectionCall
    endpoints = [SimpleNamespace(endpoint_id=name, model_id=name, provider='test',
        transport='http', supports_vision=vision, supports_tools=True, context_window=64000, api_key='SECRET')
        for name, vision in [('text', False), ('vision', True)]]
    runtime = SimpleNamespace(active_endpoint_id='text',
        catalogue_snapshot=lambda: LLMModelCatalogueSnapshot("text", "text", tuple(endpoints)),
        thinking_status=lambda: {'available': False, 'current': None},
        usage_snapshot=lambda: {'scope': 'resident_process', 'by_endpoint': []})
    result = LLMIntrospectionProvider(runtime).inspect(IntrospectionCall(name='inspect_llm'))
    assert [item['endpoint_id'] for item in result.structured['endpoints'] if item['supports_vision']] == ['vision']
    assert all(item['context_window'] == 64000 for item in result.structured['endpoints'])
    assert all(item['transport'] == 'http' for item in result.structured['endpoints'])
    assert 'SECRET' not in result.llm_text


def test_builtin_tool_navigation_references_declared_public_aliases():
    import ast
    import json
    import re
    from pathlib import Path
    from pal.skill.builtin_skills import builtin_declared_skills
    aliases = set()
    references = set()
    root = Path(__file__).parents[1]
    retired = set(json.loads((root / 'docs/tool_surface_review.json').read_text())['retired_tools'])
    retired_pattern = re.compile(r'\b(?:' + '|'.join(map(re.escape, sorted(retired))) + r')\b')
    stale = []
    guidance_fields = {'next_step', 'recovery_hint', 'failure_next_steps', 'recommended_next_step'}

    def check_retired(path, node):
        for value in ast.walk(node):
            if isinstance(value, ast.Constant) and isinstance(value.value, str):
                stale.extend((str(path.relative_to(root)), value.lineno, alias)
                             for alias in retired_pattern.findall(value.value))

    source_paths = [path for source_root in (root / 'python' / 'pal', root / 'plugins')
                    for path in source_root.rglob('*.py')]
    for path in source_paths:
        tree = ast.parse(path.read_text())
        for node in ast.walk(tree):
            if (('prompt' in path.stem or path.name in {'builtin_skills.py', 'skills.py', 'tool_routing.py', 'tool_guidance.py'})
                    and isinstance(node, ast.Constant) and isinstance(node.value, str)):
                check_retired(path, node)
            if isinstance(node, ast.Dict):
                fields = {key.value: value for key, value in zip(node.keys, node.values)
                          if isinstance(key, ast.Constant) and isinstance(key.value, str)}
                # Bunshin has role-owned tools authored as dictionaries.
                if 'alias' in fields and 'guidance' in fields and isinstance(fields['alias'], ast.Constant):
                    aliases.add(fields['alias'].value)
                for key in guidance_fields & fields.keys():
                    check_retired(path, fields[key])
            if isinstance(node, (ast.Assign, ast.AnnAssign, ast.AugAssign)):
                targets = node.targets if isinstance(node, ast.Assign) else [node.target]
                for target in targets:
                    if (isinstance(target, ast.Subscript) and isinstance(target.slice, ast.Constant)
                            and target.slice.value in guidance_fields and node.value is not None):
                        check_retired(path, node.value)
            if not isinstance(node, ast.Call):
                continue
            function = node.func.id if isinstance(node.func, ast.Name) else ''
            for keyword in node.keywords:
                if keyword.arg in guidance_fields:
                    check_retired(path, keyword.value)
            if function == 'capability_action':
                for keyword in node.keywords:
                    if keyword.arg == 'aliases':
                        try:
                            aliases.update(ast.literal_eval(keyword.value))
                        except (ValueError, TypeError):
                            pass  # Dynamic plugin aliases are checked at projection time.
            elif function == 'ToolGuidance':
                for keyword in node.keywords:
                    if isinstance(keyword.value, ast.Constant) and isinstance(keyword.value.value, str):
                        references.update(re.findall(r'\(use ([a-z][a-z0-9_]+)(?![a-z0-9_.])[).,]', keyword.value.value))
                        stale.extend((str(path.relative_to(root)), node.lineno, alias)
                                     for alias in retired_pattern.findall(keyword.value.value))
            elif function == 'ToolAffordance':
                for keyword in node.keywords:
                    if keyword.arg == 'tool' and isinstance(keyword.value, ast.Constant):
                        references.add(keyword.value.value)
                        check_retired(path, keyword.value)
                    elif keyword.arg == 'arguments' and isinstance(keyword.value, ast.Dict):
                        for key, value in zip(keyword.value.keys, keyword.value.values):
                            if (isinstance(key, ast.Constant) and key.value == 'name'
                                    and isinstance(value, ast.Constant) and isinstance(value.value, str)):
                                references.add(value.value)
                    elif keyword.arg == 'reason':
                        check_retired(path, keyword.value)
            elif function in {'NextToolHint', 'Field'}:
                for keyword in node.keywords:
                    if not isinstance(keyword.value, ast.Constant) or not isinstance(keyword.value.value, str):
                        continue
                    if function == 'NextToolHint' and keyword.arg == 'name':
                        references.add(keyword.value.value)
                    elif function == 'Field' and keyword.arg == 'description':
                        stale.extend((str(path.relative_to(root)), node.lineno, alias)
                                     for alias in retired_pattern.findall(keyword.value.value))
    for skill in builtin_declared_skills():
        references.update(skill.capability_refs)
    assert not aliases & retired, sorted(aliases & retired)
    assert not references - aliases, sorted(references - aliases)
    assert not stale, stale


def test_current_tool_navigation_guides_do_not_contain_retired_aliases():
    import re
    from pathlib import Path

    root = Path(__file__).parents[1]
    retired = set(json.loads((root / 'docs/tool_surface_review.json').read_text())['retired_tools'])
    retired.update({
        'tool_search', 'tool_read', 'tool_call', 'file_read', 'file_edit', 'file_write',
        'memory_update', 'memory_delete', 'plugin_attach', 'plugin_detach', 'plugin_reload',
        'plugin_rescan', 'channel_reload_provider', 'channel_restart_endpoint', 'channel_provider_rescan',
    })
    pattern = re.compile(r'\b(?:' + '|'.join(map(re.escape, sorted(retired))) + r')\b')
    # Operational navigation guides must use current names. Detailed contracts
    # can retain explicit retirement notes; historical plans remain evidence.
    paths = ['README.md', 'python/pal/execution/README.md', *(
        f'docs/{name}.md' for name in (
            'capability_forest_structure', 'current_implementation_notes', 'pal_channel_contract',
            'pal_execution_contract', 'pal_package_installation', 'pal_runtime_stack',
            'pal_tool_efficiency', 'pal_web_fetch_contract', 'tool_output_snapshots',
            'continuity_optimization'))]
    stale = [(path, number, alias) for path in paths
             for number, line in enumerate((root / path).read_text().splitlines(), 1)
             for alias in pattern.findall(line)]
    assert not stale, stale


@pytest.mark.parametrize("top_k", [None, 5])
def test_partial_purpose_candidate_discloses_missing_web_capability(runtime, top_k):
    args = {"query": "read file from web"}
    if top_k is not None:
        args["top_k"] = top_k
    result = runtime.execute_tool(new_tool_call(name="search_tools", args=args))
    assert runtime._search_keywords(runtime.registry_generation, args)["hits"] == []
    assert [hit["alias"] for hit in result.structured["hits"]] == ["read_file"]
    assert "web" in result.structured["hits"][0]["unmatched_terms"]
    assert result.structured["hits"][0]["domain"] == "file"
    assert "file_path" in result.structured["hits"][0]["input_contract"]["properties"]
    assert "not proof" in result.structured["usage_hint"]
    scoped = runtime.execute_tool(new_tool_call(name="search_tools", args={**args, "domain": "web"}))
    assert scoped.structured["hits"] == []


@pytest.mark.parametrize("singular,plural", [
    ("cookie", "cookies"), ("dependency", "dependencies"),
    ("cache", "caches"), ("class", "classes"), ("movie", "movies"),
])
def test_keyword_stage_does_not_infer_plural_forms(runtime, singular, plural):
    alias = f"get_{singular}"
    mount_test_capability(runtime, alias=alias, canonical_path=f"op_test_{alias}",
        InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, handler=lambda _: {},
        guidance=ToolGuidance(purpose=f"Get a {singular}", use_when="Requested", do_not_use_when="Other tasks", failure_next_steps="Inspect the failure before retrying."))
    assert runtime._search_keywords(runtime.registry_generation, {"query": f"get {plural}"})["hits"] == []
    exact = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": f"get {singular}"}))
    assert [hit["alias"] for hit in exact.structured["hits"]] == [alias]


@pytest.mark.parametrize("query,alias,purpose", [
    ("read", "ready_service", "Start a service"),
    ("read browser cookie", "delete_browser_cookie", "Delete a browser cookie"),
    ("git status", "git_commit", "Create a git commit"),
    ("news", "create_new_item", "Create a new item"),
    ("install_pack", "install_package", "Install dependencies"),
])
@pytest.mark.parametrize("top_k", [None, 5])
def test_keyword_rejection_and_purpose_partial_evidence(query, alias, purpose, top_k):
    from types import SimpleNamespace
    from pal.execution.runtime import ExecutionRuntime

    generation = SimpleNamespace(search_records={alias: {"alias": alias, "purpose": purpose}})
    args = {"query": query}
    if top_k is not None:
        args["top_k"] = top_k
    assert ExecutionRuntime._search_keywords(generation, args)["hits"] == []
    result = ExecutionRuntime._search_generation(generation, args)
    if query == "read browser cookie":
        assert [hit["alias"] for hit in result["hits"]] == [alias]
        assert result["hits"][0]["unmatched_terms"] == ["read"]
        assert result["hits"][0]["purpose"] == purpose
        assert "not proof" in result["usage_hint"]
    else:
        assert result["hits"] == []
