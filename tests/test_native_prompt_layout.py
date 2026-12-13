from __future__ import annotations

from dataclasses import replace
import random
from types import SimpleNamespace

import pytest

from pal.core.native_prompt_layout import NativePromptLayout
from tests.legacy_host.prompt_compiler import PromptCompiler
from pal.shared.prompting import PromptAssemblyContext, PromptFragment
from tests.core_factory import build_context
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def layout(native_module):
    if not getattr(native_module, "PROMPT_LAYOUT_ENABLED", False):
        pytest.skip("native prompt layout required")
    return NativePromptLayout(native_module)


def fragment(section, target, title="", content="text", priority=100, **meta):
    return PromptFragment(section, title, content, priority, {"prompt_target": target, **meta})


def stable_ids(request):
    # Fresh IR identities differ on every compile; compare everything else.
    return replace(request, messages=tuple(
        replace(message, message_id=str(index)) for index, message in enumerate(request.messages)))


def context_for(fragments):
    fragments = tuple(fragments)
    context = build_context()
    context.prompt_fragment_registry.register(SimpleNamespace(provider_id="fixture", module_id="fixture",
        build_prompt_fragments=lambda _: list(fragments)))
    return context


def test_native_layout_matches_portable_for_all_sections_and_ordering(layout, monkeypatch):
    fragments = [fragment(section, "system", priority=5) for section in (
        "system_surfaces", "rules", "identity", "tool_policy", "source_of_truth", "priority",
        "mutation_policy", "prompt_context_policy", "memory_system")]
    fragments += [fragment(section, "developer", priority=4) for section in (
        "persona", "role_contract", "operating_guidance", "task_flow", "tool_routing", "tool_efficiency",
        "memory_routing", "skill_learning", "knowledge_storage_boundary", "requirements_brief",
        "requirements_policy", "task_acceptance", "task_acceptance_policy", "output_contract")]
    fragments += [fragment("persona", "developer", "Z", priority=4), fragment("persona", "developer", "A", priority=4)]
    fragments += [fragment("memory", "user_context", block_id=block) for block in (
        "memory_working_memory", "l1_recent_context_a", "memory_current_summary", "other", "l1_recent_context_b")]
    fragments += [fragment("artifact", "user_context"), fragment("runtime", "runtime_reminder", block_id="skill_guide"),
                  fragment("task_flow", "runtime_reminder", block_id="task_flow", source_priority=2),
                  fragment("control", "runtime_reminder", title="Control"),
                  fragment("memory", "user_context", content="   "),
                  fragment("memory", "user_context", content="", block_id="l1_recent_context_call", role="assistant", tool_calls=[{}])]
    context = context_for(reversed(fragments))
    try:
        assembly = PromptAssemblyContext(metadata={"observation_blocks": ["observation"], "finalization_directive": "finish"})
        portable = PromptCompiler(context).build_prompt_ir(assembly)
        for method in ("_order_system_blocks", "_order_developer_blocks", "_order_user_context_blocks",
                       "_order_runtime_reminder_blocks", "_normalize_prompt_section", "_validate_prompt_target"):
            monkeypatch.setattr(PromptCompiler, method, lambda *a, **kw: pytest.fail("native layout used portable decision"))
        actual = PromptCompiler(context, layout).build_prompt_ir(assembly)
        assert actual == portable
        # The same fragment plan produces exact grouped/escaped wire text.
        old_compiler = PromptCompiler(context)
        native_compiler = PromptCompiler(context, layout)
        assert native_compiler._render_system_blocks(actual.system_blocks) == old_compiler._render_system_blocks(portable.system_blocks)
        assert native_compiler._render_system_blocks(actual.developer_blocks) == old_compiler._render_system_blocks(portable.developer_blocks)
        assert native_compiler._render_runtime_reminder_guidance(actual.runtime_reminder_blocks) == old_compiler._render_runtime_reminder_guidance(portable.runtime_reminder_blocks)
    finally:
        context.execution_runtime.shutdown()


@pytest.mark.parametrize("section,target", [("unknown", "system"), ("identity", "developer"), ("artifact", "runtime_reminder")])
def test_native_layout_public_validation_matches_portable(layout, section, target):
    context = context_for([fragment(section, target)])
    try:
        with pytest.raises(ValueError) as expected:
            PromptCompiler(context).build_prompt_ir(PromptAssemblyContext())
        with pytest.raises(ValueError) as actual:
            PromptCompiler(context, layout).build_prompt_ir(PromptAssemblyContext())
        assert str(actual.value) == str(expected.value)
        if layout.supports_surface:
            with pytest.raises(ValueError) as warm:
                PromptCompiler(context, layout).build_canonical_prompt(PromptAssemblyContext(
                    native_l1_surface=True, metadata={"prompt_epoch_warm": True, "active_l1_owns_primary_input": True}))
            assert str(warm.value) == str(expected.value)
    finally:
        context.execution_runtime.shutdown()


@pytest.mark.parametrize("freeze", [False, True])
def test_native_surface_candidates_and_reminder_match_portable(layout, freeze, monkeypatch):
    if not layout.supports_surface:
        pytest.skip("native prompt surface contract required")
    context = context_for([
        fragment("identity", "system", "identity"),
        fragment("persona", "developer", "persona"),
        fragment("tool_routing", "developer", "routing"),
        fragment("output_contract", "developer", "contract"),
        fragment("memory", "user_context", "summary", block_id="memory_current_summary"),
        fragment("memory", "user_context", "recent", block_id="l1_recent_context_one"),
        fragment("artifact", "user_context", "reference", content="authored reference 继续",
                 block_id="artifact-ref", raw_user_context=True),
        fragment("runtime", "runtime_reminder", "guide", content="guide", block_id="memory_guide"),
        fragment("runtime", "runtime_reminder", "state", history_state={"active": True}),
        fragment("runtime", "runtime_reminder", "event", block_id="event", event_id="e",
                 coverage_kind="event", source_revision=7),
    ])
    try:
        assembly = PromptAssemblyContext(metadata={"prompt_epoch_pinned": freeze,
            "observation_blocks": ["observation"], "finalization_directive": "finish"})
        portable = PromptCompiler(context).build_canonical_prompt(assembly)
        compiler = PromptCompiler(context, layout)
        def forbidden(*args, **kwargs):
            pytest.fail("native surface used portable classification")
        monkeypatch.setattr(compiler, "_context_candidates", forbidden)
        monkeypatch.setattr(compiler, "_render_runtime_reminder_guidance", forbidden)
        monkeypatch.setattr("tests.legacy_host.prompt_compiler.render_runtime_reminder", forbidden)
        monkeypatch.setattr("tests.legacy_host.prompt_compiler.normalize_prompt_messages", forbidden)
        monkeypatch.setattr(layout, "plan_surface", forbidden)  # no resend of native-owned placement
        actual = compiler.build_canonical_prompt(assembly)
        assert actual.metadata == portable.metadata
        assert "prompt_ir" not in actual.metadata
        assert [(m.role, m.parts) for m in actual.messages] == [(m.role, m.parts) for m in portable.messages]
    finally:
        context.execution_runtime.shutdown()


@pytest.mark.parametrize("warm", [False, True])
def test_admitted_native_l1_does_not_render_discarded_user_projection(layout, monkeypatch, warm):
    if not layout.supports_surface:
        pytest.skip("native prompt surface contract required")
    context = context_for([
        fragment("identity", "system", "identity", content="  identity 中文  ", priority=20),
        fragment("identity", "system", "second", content="second identity", priority=10),
        fragment("persona", "developer", "persona", content="persona"),
        fragment("output_contract", "developer", "format", content="format"),
        fragment("memory", "user_context", "summary", block_id="memory_current_summary"),
        fragment("memory", "user_context", "recent", block_id="l1_recent_context_one"),
        fragment("artifact", "user_context", "reference", content="authored reference",
                 block_id="artifact-ref", raw_user_context=True),
    ])
    try:
        compiler = PromptCompiler(context, layout)
        metadata = {"active_l1_owns_primary_input": True, "prompt_epoch_warm": warm, "prompt_epoch_pinned": warm}
        oracle = PromptCompiler(context).build_canonical_prompt(PromptAssemblyContext(metadata=metadata))
        original = compiler._render_user_context_parts
        reads = []
        def read(block):
            reads.append(block.block_id)
            return original(block)
        def no_recent(*args):
            pytest.fail("native L1 rebuilt recent conversation")
        monkeypatch.setattr(compiler, "_render_user_context_parts", read)
        monkeypatch.setattr(compiler, "_render_l1_context_message", no_recent)
        with monkeypatch.context() as scoped:
            def no_materialization(*args, **kwargs):
                pytest.fail("native L1 recreated the full Python prompt document")
            scoped.setattr(compiler, "_native_prompt_ir", no_materialization)
            scoped.setattr(compiler, "collect_prompt_fragments", no_materialization)
            scoped.setattr(compiler, "_compile_prompt_ir_messages", no_materialization)
            scoped.setattr(layout, "_decode_layout", no_materialization)
            scoped.setattr(layout, "normalize_messages", no_materialization)
            scoped.setattr(layout, "render_system", no_materialization)
            actual = compiler.build_canonical_prompt(PromptAssemblyContext(metadata=metadata, native_l1_surface=True))
        assert actual.metadata == oracle.metadata
        assert reads == ["artifact-ref"]
        expected = [(m.role, m.parts) for m in oracle.messages if m.role in ("system", "developer")]
        assert [(m.role, m.parts) for m in actual.messages] == expected
        assert bool(actual.messages) is not warm
        with pytest.raises(RuntimeError, match="admitted input owner"):
            compiler.build_canonical_prompt(PromptAssemblyContext(native_l1_surface=True))
    finally:
        context.execution_runtime.shutdown()


@pytest.mark.parametrize("priority", ["high", "", "__", "a💡/b", "__a---b__", "　odd　label__", "a\0b"])
@pytest.mark.parametrize("body", ["", "　\t", "  中文🙂\n ", "line\0with null"])
def test_native_attributed_reminder_matches_portable_text(layout, priority, body):
    from pal.shared.prompt_rendering import render_runtime_reminder

    assert layout.render_reminder(body, priority) == render_runtime_reminder(body, priority=priority)


@pytest.mark.parametrize("body,metadata", [
    ("　body\n ", {}),
    ("　body\n ", {"raw_user_context": True, "runtime_context_kind": "memory"}),
    ("body", {"runtime_context_kind": "odd💡/kind", "content_parts": [{"type": "text", "text": "literal"}]}),
    ("   ", {"runtime_context_kind": "artifact", "content_parts": [{"type": "text", "text": "literal"}, "ignored"]}),
    ("   ", {"runtime_context_kind": "skill", "content_parts": ["ignored"]}),
    ("　", {"runtime_context_kind": "memory"}),
    ("->empty", {"runtime_context_kind": "search"}),
    ("raw\0text", {"raw_user_context": True, "runtime_context_kind": "__"}),
])
def test_native_context_text_matches_portable_and_does_not_call_python_renderer(layout, body, metadata, monkeypatch):
    from pal.shared.prompting import PromptIRBlock

    portable = PromptCompiler(SimpleNamespace())
    native = PromptCompiler(SimpleNamespace(), layout)
    for compiler in (portable, native):
        monkeypatch.setattr(compiler, "_project_llm_text", lambda value: "" if value == "->empty" else "  " + str(value) + "　")
    block = PromptIRBlock(block_id="test", title="　标题 ", content=body, metadata=metadata)
    expected = portable._render_user_context_parts(block)
    for name in ("render_runtime_context_update", "render_system_reminder"):
        monkeypatch.setattr("tests.legacy_host.prompt_compiler." + name, lambda *args: pytest.fail("native text render used portable formatter"))
    assert native._render_user_context_parts(block) == expected


@pytest.mark.parametrize("version", [0, 1])
def test_native_layout_refuses_old_text_renderer_contract(version):
    module = SimpleNamespace(PROMPT_LAYOUT_ENABLED=1, PROMPT_TEXT_RENDER_ENABLED=version)
    with pytest.raises(RuntimeError, match="native prompt text render contract unavailable"):
        NativePromptLayout(module)


def test_native_render_trim_matches_python_unicode_edge_scalars(layout):
    from pal.shared.prompt_rendering import render_runtime_reminder

    whitespace = "".join(chr(cp) for cp in range(0x110000) if chr(cp).isspace())
    for body in (whitespace, whitespace + "𐐀中文🙂" + whitespace,
                 whitespace + "\0" + whitespace, "𐐀" + whitespace + "🙂", "\ufeff" + whitespace):
        assert layout.render_reminder(body) == render_runtime_reminder(body)


def test_native_user_document_normalization_matches_portable(layout):
    from tests.legacy_host.prompt_compiler import normalize_prompt_messages
    import copy
    import random

    parts = [
        "",
        "　",
        "  hello  ",
        "　中文🙂\n",
        "a\0b",
        [],
        [{"type": "text", "text": " literal　"}, None],
        [{"type": "image", "id": "sample", "details": {"opaque": 2**90}}],
        None,
        42,
        True,
    ]
    roles = ["user", " user　", "assistant", "system", "developer", None]
    rng = random.Random(20261207)
    fixtures = [
        [{"role": "user", "content": value}, {"role": "user", "content": tail},
         {"role": "user", "content": third, "extra": "opaque"}]
        for value in parts for tail in parts for third in ("tail", parts[6])
    ]
    for _ in range(150):
        fixtures.append([{"role": rng.choice(roles), "content": rng.choice(parts), "index": i}
                         for i in range(rng.randrange(12))])
    fixtures.extend([[], [None, {"role": "user", "content": "text"}],
                     [{"role": "user", "content": [{"type": "text", "text": str(i)}]} for i in range(500)]])
    for rows in fixtures:
        original = copy.deepcopy(rows)
        assert layout.normalize_messages(rows) == normalize_prompt_messages(rows)
        assert rows == original


def test_native_user_document_receipt_rejects_foreign_part_and_wrong_extent(layout, monkeypatch):
    messages = [{"role": "user", "content": [{"type": "text", "text": "first"}]},
                {"role": "user", "content": "next"},
                {"role": "assistant", "content": "barrier"},
                {"role": "user", "content": [{"type": "text", "text": "last"}]}]
    class Refusal:
        def __init__(self, result):
            self.result = result
        def normalize_user_text(self, rows):
            return self.result
    for result, diagnostic in [
        (((2, (1,)), (1, None), (1, None)), "part identity"),
        (((5, "changed"),), "invalid extent"),
        (((2, "changed"),), "incomplete extent"),
    ]:
        monkeypatch.setattr(layout, "_native", Refusal(result))
        with pytest.raises(RuntimeError, match=diagnostic):
            layout.normalize_messages(messages)


@pytest.mark.parametrize("freeze", [False, True])
def test_warm_native_surface_inventory_matches_complete_layout(layout, freeze, monkeypatch):
    from pal.shared.prompting import PromptIRBlock

    fragments = [
        fragment("identity", "system", content="stable"),
        fragment("persona", "developer", content="persona"),
        fragment("output_contract", "developer", content="output"),
        fragment("memory", "user_context", block_id="memory_current_summary", content="old summary"),
        fragment("memory", "user_context", block_id="l1_recent_context_x", content="old message"),
        fragment("artifact", "user_context", block_id="ref", content="authored reference"),
        fragment("runtime", "runtime_reminder", block_id="state", content="state", history_state={"revision": 7}),
        fragment("runtime", "runtime_reminder", block_id="event", content="new contribution", event_id="e"),
    ]
    overlays = [PromptIRBlock("overlay", "Overlay", "text", {"history_state": {"revision": 8}})]
    groups, surface = layout.compile_surface(fragments, overlays, freeze_persona=freeze)
    materialized = []
    original = layout._block_from_placement
    def make_block(placement, *args):
        materialized.append(placement[2])
        return original(placement, *args)
    monkeypatch.setattr(layout, "_block_from_placement", make_block)
    warm = layout.compile_l1_surface(fragments, overlays, freeze_persona=freeze, project=None)
    assert warm.surface == surface
    assert warm.system == tuple(block.block_id for block in groups[0])
    assert warm.developer == tuple(block.block_id for block in groups[1])
    assert warm.user == tuple(block.block_id for block in groups[2])
    assert warm.reminder == tuple(block.block_id for block in groups[3] if "history_state" not in block.metadata)
    assert warm.history_states == {block.block_id: block.metadata["history_state"]
                                   for block in groups[3] if "history_state" in block.metadata}
    assert materialized == [entry.block.block_id for entry in surface]
    assert not {"identity", "memory_current_summary", "l1_recent_context_x", "state", "overlay"}.intersection(materialized)

    def project(value):
        return "  " + value.replace("stable", "projected") + "　"

    expected = tuple((role, text) for role, blocks in zip(("system", "developer"), groups[:2])
                     if (text := layout.render_system(blocks, project)))
    binding = layout._native
    calls = []
    class OnlyJoinedSurface:
        def compile_l1_surface(self, value):
            calls.append(value)
            return binding.compile_l1_surface(value)
        def __getattr__(self, name):
            if name in {"compile_surface", "group"}:
                pytest.fail("L1 surface split native placement and grouping into separate calls")
            return getattr(binding, name)
    monkeypatch.setattr(layout, "_native", OnlyJoinedSurface())
    cold = layout.compile_l1_surface(fragments, overlays, freeze_persona=freeze, project=project)
    assert cold.preamble == expected
    assert cold.history_states == warm.history_states and cold.surface == warm.surface
    assert cold.metadata() == warm.metadata()
    assert calls[-1][2] is True and len(calls[-1][1]) == len(fragments) + len(overlays)
    again = layout.compile_l1_surface(fragments, overlays, freeze_persona=freeze, project=None)
    assert again == warm and calls[-1][1] == () and calls[-1][2] is False


@pytest.mark.parametrize("version", [0, 1])
def test_native_layout_refuses_old_l1_surface_contract(version):
    module = SimpleNamespace(PROMPT_LAYOUT_ENABLED=1, PROMPT_TEXT_RENDER_ENABLED=2, PROMPT_SURFACE_ENABLED=version,
                             PromptLayout=lambda _: pytest.fail("old surface attempted construction"))
    with pytest.raises(RuntimeError, match="native prompt surface contract unavailable"):
        NativePromptLayout(module)


def test_native_ordering_receives_raw_provider_ordinals(layout, monkeypatch):
    context = context_for([
        fragment("identity", "system", content="last", priority=20),
        fragment("identity", "system", content="first", priority=10),
        fragment("identity", "system", content="second", priority=10),
        fragment("memory", "user_context", content="later memory", priority=30, block_id="l1_recent_context_a"),
        fragment("persona", "developer", content="zero", priority=0),
        fragment("persona", "developer", content="positive", priority=20),
        fragment("persona", "developer", content="negative", priority=-1),
    ])
    context.prompt_fragment_registry.register(SimpleNamespace(
        provider_id="other", module_id="other",
        build_prompt_fragments=lambda _: [
            fragment("identity", "system", content="third", priority=10),
            fragment("memory", "user_context", content="earlier memory", priority=1, block_id="l1_recent_context_b"),
        ]))
    assembly = PromptAssemblyContext()
    try:
        portable = PromptCompiler(context)
        expected = portable.build_prompt_ir(assembly)
        assert [b.content for b in expected.system_blocks] == ["first", "second", "third", "last"]
        assert [b.content for b in expected.user_context_blocks] == ["earlier memory", "later memory"]
        assert [b.content for b in expected.developer_blocks] == ["negative", "positive", "zero"]
        assert expected.developer_blocks[-1].metadata["source_priority"] == 0
        compiler = PromptCompiler(context, layout)
        assert [f.content for f in compiler._collect_authored_fragments(assembly)][:3] == ["last", "first", "second"]
        with monkeypatch.context() as scoped:
            scoped.setattr(compiler, "collect_prompt_fragments", lambda *a: pytest.fail("native used Python sorting"))
            assert compiler.build_prompt_ir(assembly) == expected
            assert stable_ids(compiler.build_canonical_prompt(assembly)) == stable_ids(portable.build_canonical_prompt(assembly))
    finally:
        context.execution_runtime.shutdown()


def test_native_ordered_refusal_matches_portable_priority(layout):
    context = context_for([fragment("unknown", "system", priority=20),
                           fragment("identity", "developer", priority=10)])
    try:
        with pytest.raises(ValueError) as expected:
            PromptCompiler(context).build_prompt_ir(PromptAssemblyContext())
        with pytest.raises(ValueError) as actual:
            PromptCompiler(context, layout).build_prompt_ir(PromptAssemblyContext())
        assert str(actual.value) == str(expected.value)
    finally:
        context.execution_runtime.shutdown()


def test_native_layout_refuses_before_constructing_without_source_order_contract():
    module = SimpleNamespace(PROMPT_LAYOUT_ENABLED=1, PROMPT_TEXT_RENDER_ENABLED=2, PROMPT_SURFACE_ENABLED=2,
                             PromptLayout=lambda _: pytest.fail("old layout attempted construction"))
    with pytest.raises(RuntimeError, match="native prompt fragment order contract unavailable"):
        NativePromptLayout(module)


def test_native_multi_provider_ordering_corpus(layout):
    sections = (("identity", "system"), ("rules", "system"), ("persona", "developer"),
                ("operating_guidance", "developer"), ("memory", "user_context"), ("runtime", "runtime_reminder"))
    for seed in range(40):
        rng = random.Random(seed)
        context = build_context()
        try:
            for provider in range(3):
                fragments = []
                for ordinal in range(12):
                    section, target = rng.choice(sections)
                    metadata = {"prompt_target": target}
                    if section == "memory":
                        metadata["block_id"] = rng.choice(
                            [f"l1_recent_context_{ordinal}", "memory_current_summary", "other"])
                    if section == "runtime":
                        metadata.update(block_id="test_reminder", source_priority=rng.choice([1, 10, 1000]))
                    fragments.append(PromptFragment(section, rng.choice(["A", "Z", ""]),
                        rng.choice(["中文", "text", "  ", f"{provider}:{ordinal}"]),
                        rng.choice([-3, 0, 1, 1, 20]), metadata))
                context.prompt_fragment_registry.register(SimpleNamespace(
                    provider_id=str(provider), module_id=str(provider),
                    build_prompt_fragments=lambda _, rows=tuple(fragments): list(rows)))
            old = PromptCompiler(context)
            native = PromptCompiler(context, layout)
            assembly = PromptAssemblyContext()
            assert native.build_prompt_ir(assembly) == old.build_prompt_ir(assembly), seed
            assert stable_ids(native.build_canonical_prompt(assembly)) == stable_ids(old.build_canonical_prompt(assembly)), seed
        finally:
            context.execution_runtime.shutdown()
