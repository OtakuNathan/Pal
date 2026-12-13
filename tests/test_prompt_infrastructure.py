from __future__ import annotations
from pal.execution.runtime import ExecutionRuntime
from pal.shared.ports import PortRegistry

from dataclasses import dataclass
from types import SimpleNamespace

import pytest

from tests.legacy_host.prompt_compiler import PromptCompiler
from pal.core.prompt_fragment_registry import PromptFragmentRegistry
from pal.shared import PromptAssemblyContext, PromptFragment


@dataclass
class _Provider:
    provider_id: str
    module_id: str
    fragments: tuple[PromptFragment, ...] = ()

    def build_prompt_fragments(
        self,
        _context: PromptAssemblyContext,
    ) -> list[PromptFragment]:
        return list(self.fragments)


def _compiler(*providers: _Provider) -> PromptCompiler:
    registry = PromptFragmentRegistry()
    for provider in providers:
        registry.register(provider)
    return PromptCompiler(
        SimpleNamespace(
            prompt_fragment_registry=registry,
            execution_runtime=ExecutionRuntime(),
            port_registry=PortRegistry({}),
            require_port=lambda _key: (_ for _ in ()).throw(KeyError(_key)),
        )
    )


def test_output_contract_is_projected_into_prompt_ir() -> None:
    compiler = _compiler(
        _Provider(
            provider_id="test.output_contract",
            module_id="test",
            fragments=(
                PromptFragment(
                    section="task_acceptance",
                    title="Bound Invocation",
                    content="Perform the bound task.",
                    metadata={"prompt_target": "developer"},
                ),
                PromptFragment(
                    section="output_contract",
                    title="Output Contract",
                    content="Call the terminal submission tool exactly once.",
                    metadata={"prompt_target": "developer"},
                ),
            ),
        )
    )

    prompt_ir = compiler.build_prompt_ir(
        PromptAssemblyContext(metadata={"memory_pack": None})
    )

    assert not prompt_ir.system_blocks
    assert [block.block_id for block in prompt_ir.developer_blocks] == [
        "task_acceptance",
        "output_contract",
    ]
    assert prompt_ir.developer_blocks[-1].content == (
        "Call the terminal submission tool exactly once."
    )


def test_unknown_prompt_section_fails_closed() -> None:
    compiler = _compiler(
        _Provider(
            provider_id="test.typo",
            module_id="test",
            fragments=(
                PromptFragment(
                    section="ouptut_contract",
                    title="Typo",
                    content="This must not disappear silently.",
                    metadata={"prompt_target": "system"},
                ),
            ),
        )
    )

    with pytest.raises(ValueError, match="unknown prompt fragment section"):
        compiler.build_prompt_ir(
            PromptAssemblyContext(metadata={"memory_pack": None})
        )


def test_prompt_fragment_target_must_be_explicit() -> None:
    with pytest.raises(
        ValueError,
        match="prompt fragment must declare metadata.prompt_target",
    ):
        PromptFragment(
            section="operating_rules",
            title="Implicit target",
            content="This must not silently become system content.",
        )


def test_dynamic_section_cannot_explicitly_target_system() -> None:
    compiler = _compiler(
        _Provider(
            provider_id="test.dynamic_system",
            module_id="test",
            fragments=(
                PromptFragment(
                    section="skill_guide",
                    title="Misrouted dynamic state",
                    content="This must remain outside the system prompt.",
                    metadata={"prompt_target": "system"},
                ),
            ),
        )
    )

    with pytest.raises(
        ValueError,
        match="must target developer",
    ):
        compiler.build_prompt_ir(
            PromptAssemblyContext(metadata={"memory_pack": None})
        )


def test_prompt_provider_id_collision_is_rejected_without_changing_owner() -> None:
    registry = PromptFragmentRegistry()
    original = _Provider(provider_id="shared.id", module_id="module_a")
    collision = _Provider(provider_id="shared.id", module_id="module_b")
    registry.register(original)

    with pytest.raises(ValueError, match="prompt fragment provider already registered"):
        registry.register(collision)

    assert registry.list_for_prompt() == (original,)
    assert registry.by_module == {"module_a": ["shared.id"]}


def test_registering_same_prompt_provider_object_is_idempotent() -> None:
    registry = PromptFragmentRegistry()
    provider = _Provider(provider_id="same.id", module_id="module_a")

    registry.register(provider)
    registry.register(provider)

    assert registry.list_for_prompt() == (provider,)
    assert registry.by_module == {"module_a": ["same.id"]}


def test_bunshin_role_contract_survives_without_advisor_policy() -> None:
    from pal.bunshin.prompt_adapter import BunshinPromptFragmentProvider

    provider = BunshinPromptFragmentProvider(
        scaffold_factory=lambda: {"behavior": "Review the bound implementation and report defects."},
        role_context_factory=lambda: "",
    )
    compiler = _compiler(provider)
    prompt = compiler.build_prompt_ir(PromptAssemblyContext(metadata={"memory_pack": None}))
    role = next(block for block in prompt.developer_blocks if block.block_id == "role_contract")
    assert "Review the bound implementation" in role.content
    assert "<pal_defaults" not in role.content
    assert all("behavior_guidance" not in block.block_id for block in prompt.developer_blocks)
    rendered = compiler._render_system_blocks(prompt.developer_blocks)
    assert "Review the bound implementation" in rendered
    assert "behavior-owned routing" not in rendered
