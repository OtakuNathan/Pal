"""The repository instructions are shared, static and scoped."""

from types import SimpleNamespace

from pal.bunshin.profiles import BunshinProfile, load_builtin_bunshin_profiles
from pal.bunshin.prompt_adapter import BunshinPromptFragmentProvider
from tests.legacy_host.prompt import MinimalOperatingRulesPromptFragmentProvider
from pal.shared.messages import BunshinInvocationPack
from pal.shared.prompting import PromptAssemblyContext
from pal.shared.repository_guidance import REPOSITORY_WORK_GUIDANCE
from tests.legacy_host.core_instruction_policy import CORE_SYSTEM_INSTRUCTIONS


def test_core_repository_guidance_is_one_static_developer_fragment():
    fragments = MinimalOperatingRulesPromptFragmentProvider().build_prompt_fragments(PromptAssemblyContext())
    matches = [fragment for fragment in fragments if REPOSITORY_WORK_GUIDANCE in fragment.content]
    assert len(matches) == 1
    assert matches[0].section == "operating_guidance"
    assert matches[0].metadata["prompt_target"] == "developer"
    assert matches[0].content.count(REPOSITORY_WORK_GUIDANCE) == 1




def test_repository_guidance_preserves_scope_and_higher_priority_constraints():
    assert "root AGENTS.md" in REPOSITORY_WORK_GUIDANCE
    assert "local AGENTS.md" in REPOSITORY_WORK_GUIDANCE
    assert "branch/worktree discipline" in REPOSITORY_WORK_GUIDANCE
    assert "focused checks" in REPOSITORY_WORK_GUIDANCE
    assert "full acceptance gates" in REPOSITORY_WORK_GUIDANCE
    assert "remain read-only" in REPOSITORY_WORK_GUIDANCE
    assert "do not independently grant authority" in REPOSITORY_WORK_GUIDANCE


def test_core_system_instructions_are_shared_exact_static_authors():
    fragments = MinimalOperatingRulesPromptFragmentProvider().build_prompt_fragments(PromptAssemblyContext())
    for policy in CORE_SYSTEM_INSTRUCTIONS:
        matches = [fragment for fragment in fragments if fragment.section == policy.section]
        assert len(matches) == 1
        fragment = matches[0]
        assert (fragment.title, fragment.content, fragment.priority, fragment.metadata) == (
            policy.title, policy.content, policy.priority, {"prompt_target": "system"})


def test_core_system_instructions_match_independent_legacy(tmp_path):
    import json
    import os
    from pathlib import Path
    import subprocess
    import sys

    import pytest

    pinned = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not pinned:
        pytest.skip("independent pinned legacy prompt provider required")
    legacy = Path(pinned).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    oracle = """
from pathlib import Path
import json, sys
from pal.core import prompt
from pal.shared.prompting import PromptAssemblyContext
assert Path(prompt.__file__).resolve().is_relative_to(Path.cwd() / "src")
sections = set(json.load(sys.stdin))
fragments = prompt.MinimalOperatingRulesPromptFragmentProvider().build_prompt_fragments(PromptAssemblyContext())
print(json.dumps([{"section": part.section, "title": part.title, "content": part.content, "priority": part.priority,
                   "target": part.metadata["prompt_target"]} for part in fragments if part.section in sections]))
"""
    result = subprocess.run([sys.executable, "-c", oracle], cwd=legacy,
        env={**os.environ, "PYTHONPATH": str(legacy / "src"), "PYTHONNOUSERSITE": "1", "HOME": str(tmp_path)},
        input=json.dumps([policy.section for policy in CORE_SYSTEM_INSTRUCTIONS]), text=True, capture_output=True, timeout=15)
    assert result.returncode == 0, result.stderr
    assert json.loads(result.stdout) == [
        {"section": policy.section, "title": policy.title, "content": policy.content,
         "priority": policy.priority, "target": "system"} for policy in CORE_SYSTEM_INSTRUCTIONS]


def test_maintenance_reference_exposes_policy_without_a_python_prompt_owner():
    from pal.core import prompt

    from tests.isolated_demo.developer.resident_preamble import section

    assert [item.section for item in prompt.CORE_SYSTEM_INSTRUCTIONS] == [
        "system_map", "source_of_truth", "prompt_context_policy", "priority", "core_policies"]
    for item in prompt.CORE_SYSTEM_INSTRUCTIONS:
        assert item.content == section(item.section).removesuffix("\n\nSkills provide reusable procedures and reference manuals.")
    assert prompt.REPOSITORY_WORK_GUIDANCE == section("repository_guidance")
    assert prompt.TOOL_ROUTING_DEVELOPER_GUIDANCE == section("tool_guidance")
    assert not hasattr(prompt, "MinimalOperatingRulesPromptFragmentProvider")
