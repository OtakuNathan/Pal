"""The repository instructions are shared, static and scoped."""

from types import SimpleNamespace

from pal.bunshin.profiles import BunshinProfile, load_builtin_bunshin_profiles
from pal.bunshin.prompt_adapter import BunshinPromptFragmentProvider
from pal.bunshin.runner_components.prompt_context import PromptContext
from pal.core.prompt import MinimalOperatingRulesPromptFragmentProvider
from pal.shared.messages import BunshinInvocationPack
from pal.shared.prompting import PromptAssemblyContext
from pal.shared.repository_guidance import REPOSITORY_WORK_GUIDANCE
from pal.shared.core_instruction_policy import CORE_SYSTEM_INSTRUCTIONS


def test_core_repository_guidance_is_one_static_developer_fragment():
    fragments = MinimalOperatingRulesPromptFragmentProvider().build_prompt_fragments(PromptAssemblyContext())
    matches = [fragment for fragment in fragments if REPOSITORY_WORK_GUIDANCE in fragment.content]
    assert len(matches) == 1
    assert matches[0].section == "operating_guidance"
    assert matches[0].metadata["prompt_target"] == "developer"
    assert matches[0].content.count(REPOSITORY_WORK_GUIDANCE) == 1


def test_software_profiles_share_repository_guidance_at_common_prompt_boundary(tmp_path):
    profiles = load_builtin_bunshin_profiles()
    software = [profile for profile in profiles if profile.profile_group == "software_engineering"]
    assert {profile.canonical_profile_id for profile in software} == {
        "software_engineering.v2_architect",
        "software_engineering.v2_reviewer",
        "software_engineering.v2_coder",
        "software_engineering.v2_verifier",
    }
    for profile in profiles:
        pack = BunshinInvocationPack("fixture", profile_group=profile.profile_group,
            profile_name=profile.profile_id, resolved_profile=profile.to_dict())
        context = PromptContext(SimpleNamespace(visible_capability_aliases=()), pack, tmp_path)
        provider = BunshinPromptFragmentProvider(context.prompt_scaffold, lambda: "")
        fragments = provider.build_prompt_fragments(PromptAssemblyContext())
        matches = [fragment for fragment in fragments if REPOSITORY_WORK_GUIDANCE in fragment.content]
        if profile.profile_group == "software_engineering":
            assert len(matches) == 1
            assert matches[0].section == "operating_guidance"
            assert matches[0].metadata["prompt_target"] == "developer"
            assert matches[0].content.count(REPOSITORY_WORK_GUIDANCE) == 1
        else:
            assert not matches
        # The shared guidance is not copied into the role's own profile or
        # inserted during historical profile deserialization.
        assert REPOSITORY_WORK_GUIDANCE not in profile.behavior_fragment
        assert BunshinProfile.from_dict(profile.to_dict()).behavior_fragment == profile.behavior_fragment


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
