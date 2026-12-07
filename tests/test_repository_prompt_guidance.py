"""The repository instructions are shared, static and scoped."""

from types import SimpleNamespace

from pal.bunshin.profiles import BunshinProfile, load_builtin_bunshin_profiles
from pal.bunshin.prompt_adapter import BunshinPromptFragmentProvider
from pal.bunshin.runner_components.prompt_context import PromptContext
from pal.core.prompt import MinimalOperatingRulesPromptFragmentProvider
from pal.shared.messages import BunshinInvocationPack
from pal.shared.prompting import PromptAssemblyContext
from pal.shared.repository_guidance import REPOSITORY_WORK_GUIDANCE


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
