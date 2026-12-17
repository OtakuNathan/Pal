"""Catalog ownership, exact selection, projection fidelity, and generation pinning."""
from __future__ import annotations

from types import SimpleNamespace

import pytest

from pal.execution.discovery_catalog import CatalogQuery
from pal.execution.native_catalog import CatalogCode, CatalogError, NativeDiscoveryCatalog, native_catalog_factory
from pal.execution.native_dispatch import native_dispatch_factory
from pal.execution.runtime import ExecutionRuntime
from pal.execution.tool_facade import EmptyToolInput, EmptyToolOutput, ToolGuidance
from pal.execution.tool_registry import ToolRegistryGeneration
from pal.execution.tool_semantics import DIRECT_NONE, INDIRECT_NONE
from tests.capability_fixture import mount_test_capability
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def factory(native_module):
    if not getattr(native_module, "EXECUTION_CATALOG_ENABLED", False):
        pytest.skip("catalog-enabled extension required")
    return native_catalog_factory(native_module)


def build(runtime, *, alias="echo_fixture", domain="fixture", execution=DIRECT_NONE):
    return mount_test_capability(
        runtime, alias=alias, canonical_path=f"op_test_{alias}",
        InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, execution=execution,
        guidance=ToolGuidance(purpose="Inspect 你好🙂 diagnostic value.", use_when="Read value.",
                              failure_next_steps="Inspect the failure before retrying.",
                              do_not_use_when="Do not modify.", search_domain=domain),
        handler=lambda _: {},
    )


def test_catalog_projection_and_search_match_portable(factory, native_module):
    reference = ExecutionRuntime()
    native = ExecutionRuntime(catalog_factory=factory, dispatch_factory=native_dispatch_factory(native_module))
    try:
        for runtime in (reference, native):
            build(runtime)
            build(runtime, alias="other_fixture", domain="other", execution=INDIRECT_NONE)
        old, new = reference.registry_generation, native.registry_generation
        assert isinstance(new.catalog, NativeDiscoveryCatalog)
        assert new.generation_hash == old.generation_hash
        assert dict(new.search_records) == dict(old.search_records)
        assert dict(new.provider_specs) == dict(old.provider_specs)
        assert new.provider_contracts() == old.provider_contracts()
        assert new.visible_domains() == old.visible_domains()
        for args in (
            {"query": "echo_fixture"}, {"query": "ECHO_FIXTURE"},
            {"domain": "fixture"}, {"domain": "fixture", "query": "diagnostic"},
            {"domain": "other", "query": "echo_fixture"},
            {"query": "diagnostic value", "facets": True},
            {"query": "你好", "top_k": 5}, {"query": "echo_fixture", "namespace": "missing"},
            {"query": "nonesuch", "domain": "missing"}, {"query": "echo_fixture", "tags": ["missing"]},
        ):
            assert ExecutionRuntime._search_generation(new, args) == ExecutionRuntime._search_generation(old, args)
        for alias in ("echo_fixture", "other_fixture", "missing"):
            assert ExecutionRuntime._read_generation_tool(new, alias) == ExecutionRuntime._read_generation_tool(old, alias)
        with pytest.raises(TypeError):
            new.search_records["echo_fixture"]["purpose"] = "changed"
        with pytest.raises(TypeError):
            new.provider_specs["echo_fixture"]["function"]["description"] = "changed"
        assert "input_contract" not in new.catalog.lexical_records["echo_fixture"]
        assert "search_text" not in new.catalog.lexical_records["echo_fixture"]
    finally:
        native.shutdown()
        reference.shutdown()


def test_generation_views_and_selection_are_pinned(factory):
    runtime = ExecutionRuntime(catalog_factory=factory)
    try:
        build(runtime)
        previous = runtime.registry_generation
        assert previous.catalog is not None
        query = CatalogQuery("fixture", "", "", "", "other_fixture", ())
        assert previous.catalog.select(query).aliases == ("echo_fixture",)
        build(runtime, alias="other_fixture", domain="fixture")
        current = runtime.registry_generation
        assert current.catalog is not None
        assert current.catalog.select(query).aliases == ("echo_fixture", "other_fixture")
        assert current.catalog.select(query).exact_alias == "other_fixture"
        assert previous.catalog.select(query).exact_alias is None
        assert "other_fixture" not in previous.provider_specs
        assert previous.catalog.read_tool("other_fixture") is None
        saved = previous.provider_specs
        del previous
        assert saved["echo_fixture"]["function"]["name"] == "echo_fixture"
    finally:
        runtime.shutdown()


def test_read_uses_catalog_not_dispatch(factory, monkeypatch):
    runtime = ExecutionRuntime(catalog_factory=factory)
    try:
        build(runtime)
        generation = runtime.registry_generation
        monkeypatch.setattr(ToolRegistryGeneration, "record_for_alias", lambda *a: pytest.fail("read crossed dispatch"))
        assert ExecutionRuntime._read_generation_tool(generation, "echo_fixture")["alias"] == "echo_fixture"
        assert ExecutionRuntime._read_generation_tool(generation, "absent") is None
    finally:
        runtime.shutdown()


def test_raw_manifest_and_typed_refusals(native_module):
    if not getattr(native_module, "EXECUTION_CATALOG_ENABLED", False):
        pytest.skip("catalog-enabled extension required")
    row = ("echo", "echo", "fixture", "", "", "", (), '{"alias":"echo"}', "", '{"alias":"echo"}')
    bad = native_module.ExecutionCatalog((9, (row, row), "{}"))
    assert bad.build_receipt() == (CatalogCode.INVALID_MANIFEST, 9)
    assert bad.select(("", "", "", "", "", ()))[0] == CatalogCode.INVALID_MANIFEST
    assert bad.payload("echo", 1) == (CatalogCode.INVALID_MANIFEST, "")
    good = native_module.ExecutionCatalog((1, (row,), "{}"))
    assert good.payload("echo", 2) == (CatalogCode.MISSING, "")
    assert good.payload("echo", 90) == (CatalogCode.INVALID_REQUEST, "")
    assert good.payload("missing", 1) == (CatalogCode.MISSING, "")
    assert good.select(("missing", "", "", "", "echo", ())) == (CatalogCode.OK, (), ("fixture",), "echo")
    with pytest.raises(TypeError):
        native_module.ExecutionCatalog((1, (row[:-1],), "{}"))


def test_absent_capability_is_explicit():
    with pytest.raises(RuntimeError, match="catalog-enabled"):
        native_catalog_factory(SimpleNamespace())


def test_catalog_refusal_cannot_retire_current_generation(factory, native_module):
    from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
    if not getattr(native_module, "EXECUTION_REGISTRY_ENABLED", False):
        pytest.skip("registry-enabled native extension required")
    owner = native_lifecycle_gate(native_module, registry=True, capacity=16)
    refuse = False

    def checked_factory(*args):
        if refuse:
            raise CatalogError(CatalogCode.INVALID_MANIFEST)
        return factory(*args)

    runtime = ExecutionRuntime(lifecycle_gate=owner, catalog_factory=checked_factory,
                               dispatch_factory=native_dispatch_factory(native_module))
    try:
        original = build(runtime)
        previous = runtime.registry_generation
        refuse = True
        with pytest.raises(CatalogError) as error:
            build(runtime, alias="unpublished", domain="fixture")
        assert error.value.code is CatalogCode.INVALID_MANIFEST
        assert runtime.registry_generation is previous
        assert original.mounted_subtree.admission.live
        assert "unpublished" not in previous.search_records
        assert previous.catalog.read_tool("echo_fixture") is not None
    finally:
        runtime.shutdown()
        owner.close()


def test_missing_published_projection_is_not_silent_missing(factory, native_module):
    if not getattr(native_module, "EXECUTION_CATALOG_ENABLED", False):
        pytest.skip("catalog-enabled extension required")

    class DamagedReceipt:
        def __init__(self, manifest):
            self.binding = native_module.ExecutionCatalog(manifest)

        def build_receipt(self):
            return self.binding.build_receipt()

        def payload(self, alias, kind):
            return (CatalogCode.MISSING, "") if alias == "echo_fixture" else self.binding.payload(alias, kind)

        def provider_batch(self):
            return self.binding.provider_batch()

        def select(self, query):
            return self.binding.select(query)

    wrapped = native_catalog_factory(SimpleNamespace(
        EXECUTION_CATALOG_ENABLED=1, ExecutionCatalog=DamagedReceipt,
    ))
    runtime = ExecutionRuntime(catalog_factory=wrapped)
    try:
        build(runtime)
        generation = runtime.registry_generation
        with pytest.raises(RuntimeError, match="published projection"):
            generation.search_records["echo_fixture"]
        with pytest.raises(RuntimeError, match="membership mismatch"):
            generation.catalog.read_tool("echo_fixture")
        assert generation.search_records.get("not_published") is None
    finally:
        runtime.shutdown()


def test_only_selected_search_projections_cross_portal(factory, native_module):
    observed = []

    class ObservedBinding:
        def __init__(self, manifest):
            self.binding = native_module.ExecutionCatalog(manifest)

        def build_receipt(self):
            return self.binding.build_receipt()

        def payload(self, alias, kind):
            observed.append((alias, kind))
            return self.binding.payload(alias, kind)

        def provider_batch(self):
            return self.binding.provider_batch()

        def select(self, query):
            return self.binding.select(query)

    wrapped = native_catalog_factory(SimpleNamespace(
        EXECUTION_CATALOG_ENABLED=1, ExecutionCatalog=ObservedBinding,
    ))
    runtime = ExecutionRuntime(catalog_factory=wrapped)
    try:
        build(runtime)
        build(runtime, alias="other_fixture", domain="other")
        observed.clear()
        generation = runtime.registry_generation
        result = ExecutionRuntime._search_generation(generation, {"domain": "fixture"})
        assert result["directory"]["total_count"] == 1
        assert not [alias for alias, kind in observed if kind == 1]
        observed.clear()
        result = ExecutionRuntime._search_generation(generation, {"domain": "fixture", "query": "echo_fixture"})
        assert [row["alias"] for row in result["hits"]] == ["echo_fixture"]
        assert [alias for alias, kind in observed if kind == 1] == ["echo_fixture"]
    finally:
        runtime.shutdown()


def test_provider_compatibility_view_is_frozen_once_per_generation(factory, native_module):
    batches = []

    class ObservedBinding:
        def __init__(self, manifest):
            self.binding = native_module.ExecutionCatalog(manifest)
            self.generation = manifest[0]

        def build_receipt(self):
            return self.binding.build_receipt()

        def payload(self, alias, kind):
            return self.binding.payload(alias, kind)

        def provider_batch(self):
            batches.append(self.generation)
            return self.binding.provider_batch()

        def select(self, query):
            return self.binding.select(query)

    wrapped = native_catalog_factory(SimpleNamespace(
        EXECUTION_CATALOG_ENABLED=1, ExecutionCatalog=ObservedBinding,
    ))
    runtime = ExecutionRuntime(catalog_factory=wrapped)
    try:
        build(runtime)
        previous = runtime.registry_generation
        assert not batches
        first = previous.provider_contracts()
        second = previous.provider_contracts()
        assert batches == [previous.generation_id]
        assert first == second and first[0] is not second[0]
        assert first[0]["function"] is second[0]["function"]
        assert previous.provider_specs["echo_fixture"]["function"] is first[0]["function"]
        first[0]["type"] = "caller-local"
        assert second[0]["type"] == "function"
        with pytest.raises(TypeError):
            second[0]["function"]["name"] = "changed"
        build(runtime, alias="new_fixture")
        current = runtime.registry_generation
        assert [value["function"]["name"] for value in current.provider_contracts()] == ["echo_fixture", "new_fixture"]
        assert batches == [previous.generation_id, current.generation_id]
        assert len(previous.provider_contracts()) == 1
    finally:
        runtime.shutdown()


def test_incomplete_provider_batch_never_publishes_cache(factory, native_module):
    refuse = True

    class IncompleteBinding:
        def __init__(self, manifest):
            self.binding = native_module.ExecutionCatalog(manifest)

        def build_receipt(self):
            return self.binding.build_receipt()

        def payload(self, alias, kind):
            return self.binding.payload(alias, kind)

        def provider_batch(self):
            return (CatalogCode.OK, ()) if refuse else self.binding.provider_batch()

        def select(self, query):
            return self.binding.select(query)

    wrapped = native_catalog_factory(SimpleNamespace(
        EXECUTION_CATALOG_ENABLED=1, ExecutionCatalog=IncompleteBinding,
    ))
    runtime = ExecutionRuntime(catalog_factory=wrapped)
    try:
        build(runtime)
        generation = runtime.registry_generation
        with pytest.raises(RuntimeError, match="batch identity mismatch"):
            generation.provider_contracts()
        refuse = False
        assert len(generation.provider_contracts()) == 1
        assert len(generation.provider_contracts()) == 1
    finally:
        runtime.shutdown()


def test_native_catalog_compiles_domain_prompt_and_lookup_once(factory, native_module, monkeypatch):
    from tests.legacy_host.prompt import MinimalOperatingRulesPromptFragmentProvider
    from tests.legacy_host.prompt_compiler import PromptCompiler
    from pal.shared import PromptAssemblyContext
    from pal.core.prompt_fragment_registry import PromptFragmentRegistry
    from pal.execution import tool_registry
    from tests.capability_fixture import unmount_test_capability

    if not getattr(native_module, "EXECUTION_CATALOG_PRESENTATION_ENABLED", False):
        pytest.skip("native catalog presentation required")
    portable = ExecutionRuntime()
    native = ExecutionRuntime(catalog_factory=factory, dispatch_factory=native_dispatch_factory(native_module))
    try:
        handles = []
        for runtime in (portable, native):
            one = mount_test_capability(runtime, alias="eye_observe", canonical_path="op_fixture_eye_observe",
                InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, execution=DIRECT_NONE,
                guidance=ToolGuidance(purpose="Inspect camera.", use_when="Read.", do_not_use_when="Modify.",
                    failure_next_steps="Inspect the failure before retrying.",
                    search_domain="eye", search_domain_aliases=("camera lens", "sensor a", "sensor b", "sensor c", "sensor d"),
                    search_domain_description="甲" * 100), handler=lambda _: {})
            two = mount_test_capability(runtime, alias="eye_focus", canonical_path="op_fixture_eye_focus",
                InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, execution=INDIRECT_NONE,
                guidance=ToolGuidance(purpose="Inspect focus.", use_when="Read.", do_not_use_when="Modify.",
                    failure_next_steps="Inspect the failure before retrying.",
                    search_domain="eye", search_domain_aliases=("sensor e", "sensor f", "sensor g", "sensor h", "sensor i"),
                    search_domain_description="乙" * 100), handler=lambda _: {})
            handles.append((one, two))
        reference, previous = portable.registry_generation, native.registry_generation
        assert reference.generation_hash == previous.generation_hash
        expected_text = reference.domain_prompt()
        assert previous.domain_prompt() == expected_text
        assert "sensor h" not in expected_text  # prompt limit is eight, lookup is not.
        assert previous.catalog.resolve_domain("sensor i") == "eye"
        sample = "Call op_fixture_eye_observe. 你op_unknowné op_unknown 🙂op_fixture_eye_focus."
        expected_projection = reference.project_llm_text(sample)
        expected_search = ExecutionRuntime._search_generation(reference, {"domain": "sensor i"})
        fragments = PromptFragmentRegistry()
        fragments.register(MinimalOperatingRulesPromptFragmentProvider())
        compiler = PromptCompiler(SimpleNamespace(prompt_fragment_registry=fragments, execution_runtime=native))
        with monkeypatch.context() as patch:
            def forbidden(*args, **kwargs):
                pytest.fail("native catalog presentation reconstructed portable domain or alias data")
            patch.setattr(NativeDiscoveryCatalog, "domain_catalog", forbidden)
            patch.setattr(tool_registry, "_unambiguous_alias_translations", forbidden)
            assert previous.project_llm_text(sample) == expected_projection
            unchanged = "ordinary text " + "x" * 1000
            assert previous.project_llm_text(unchanged) is unchanged
            assert previous.domain_prompt() == expected_text
            assert ExecutionRuntime._search_generation(previous, {"domain": "sensor i"}) == expected_search
            for _ in range(3):
                policy = next(f.content for f in compiler.collect_prompt_fragments(PromptAssemblyContext())
                              if f.section == "tool_policy")
                assert policy.endswith(expected_text)
        unmount_test_capability(portable, handles[0][1])
        unmount_test_capability(native, handles[1][1])
        current = native.registry_generation
        assert current.domain_prompt() == portable.registry_generation.domain_prompt()
        assert current.domain_prompt() != expected_text
        assert previous.domain_prompt() == expected_text
        assert current.catalog.resolve_domain("sensor i") == "sensor i"
        assert previous.catalog.resolve_domain("sensor i") == "eye"
        assert current.project_llm_text("op_fixture_eye_focus") == "[unavailable tool reference]"
        assert previous.project_llm_text("op_fixture_eye_focus") == "eye_focus"
    finally:
        native.shutdown()
        portable.shutdown()


def test_native_catalog_projection_matches_portable_word_boundaries(native_module):
    import random
    from pal.execution.tool_registry import _project_llm_text, _unambiguous_alias_translations

    if not getattr(native_module, "EXECUTION_CATALOG_PRESENTATION_ENABLED", False):
        pytest.skip("native catalog presentation required")
    rng = random.Random(6406)
    maps = [
        {"alpha": "op_echo", "beta": "op_e", "gamma": "intro_a",
         "one": "op_duplicate", "two": "op_duplicate", "a-b": "op_"},
        {"alpha": "op_echo", "legacy": "a-b", "x-y": "é_foo",
         "create-op_ab": "intro_c", "repair": "op_ab"},
        {"left": "foo", "right": "left", "middle": "foo-bar", "fix": "op_missing"},
        {},
    ]
    for aliases in maps:
        rows = tuple((alias, alias.lower(), "", "", "", "", (), "{}", "", "{}") for alias in aliases)
        owner = native_module.ExecutionCatalog((7, rows, "", ((), tuple(aliases.items()))))
        assert owner.build_receipt() == (CatalogCode.OK, 7)
        translations = _unambiguous_alias_translations(aliases)
        tokens = [*aliases, *aliases.values(), "op_unknown", "intro_missing", "op_", "intro_", "op__",
                  "op_unknowné", "你op_unknown", "op_unknown²", "_op_echo", "op_echo-"]
        separators = ["", " ", ".", "!", "-", "_", "X", "你", "é", "🙂", "\0", "\n", "\u0301", "\ud800", "\udfff", "²"]
        for n in range(500):
            source = "".join(rng.choice(tokens) + rng.choice(separators) for _ in range(rng.randrange(1, 16)))
            code, replacement = owner.project_text(source)
            assert code == CatalogCode.OK
            assert (source if replacement is None else replacement) == _project_llm_text(source, translations, unknown="redact"), n
        assert owner.project_text("ordinary text") == (CatalogCode.OK, None)

    row = ("a", "a", "fixture", "", "", "", (), "{}", "", "{}")
    for manifest in (
        ((("fixture", ("fixture",), "", 1),), (("a", "op_a"),)),  # duplicate owner alias
        ((("wrong", (), "", 1),), (("a", "op_a"),)),              # domain mismatch
        ((("fixture", (), "", 1),), (("other", "op_a"),)),        # alias mismatch
    ):
        rejected = native_module.ExecutionCatalog((8, (row,), "", manifest))
        assert rejected.build_receipt() == (CatalogCode.INVALID_MANIFEST, 8)
        assert rejected.domain_prompt() == (CatalogCode.INVALID_MANIFEST, "")
        assert rejected.project_text("op_a") == (CatalogCode.INVALID_MANIFEST, None)
    mismatched_count = ((("fixture", (), "", 2),), (("a", "op_a"),))
    assert native_module.ExecutionCatalog((8, (row,), "", mismatched_count)).build_receipt()[0] == CatalogCode.INVALID_MANIFEST
    valid = ((("fixture", (), "description", 1),), (("a", "op_a"),))
    assert native_module.ExecutionCatalog((8, (row,), "{}", valid)).build_receipt()[0] == CatalogCode.INVALID_MANIFEST
    owner = native_module.ExecutionCatalog((8, (row,), "", valid))
    assert owner.domain_rows() == (CatalogCode.OK, (("fixture", (), "description", 1),))
    assert owner.payload("", 4) == (CatalogCode.MISSING, "")
