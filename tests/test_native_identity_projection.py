"""Native identity publication, prompt bytes and explicit refresh parity."""
from __future__ import annotations

from types import SimpleNamespace

import pytest

from pal.identity.native_projection import NativeIdentityProjection, PublishCode
from pal.identity.prompt import IdentityPromptFragmentProvider
from pal.identity.service import IdentityService
from pal.shared.prompting import PromptAssemblyContext
from tests.native_identity_fixture import resident_fragments
from tests.test_native_live_bridge import native_module  # noqa: F401


class Repository:
    def __init__(self):
        self.persona = SimpleNamespace(
            persona_id="default", display_name="Pal 中文🙂", language="zh",
            vibe="warm", tone="", core_policy=["truth", "verify"],
        )
        self.preferences = SimpleNamespace(
            preference_id="default", style_preference="concise", timezone="Asia/Shanghai",
            preferences_blob={"z": None, "一": {"quote": "'a'", "nested": [True, 2**80]},
                              "a": "  hello  ", "empty": "  ", "bool": False},
        )

    def get_persona(self):
        return self.persona

    def get_user_preferences(self):
        return self.preferences


def test_native_identity_projection_and_prompt_parity(native_module, monkeypatch):
    repository = Repository()
    portable = IdentityService(repository)
    owner = NativeIdentityProjection(native_module)
    native = IdentityService(repository, native_projection=owner)
    assert not owner.ready()
    expected = IdentityPromptFragmentProvider(portable)
    actual = IdentityPromptFragmentProvider(native)
    context = PromptAssemblyContext()
    refresh_context = PromptAssemblyContext(metadata={"prompt_epoch_refresh": True})
    assert native.get_persona() == portable.get_persona()
    assert native.get_preferences() == portable.get_preferences()
    assert native._persona_projection is None and native._preferences_projection is None
    initial = resident_fragments(expected.build_prompt_fragments(context))
    assert actual.build_prompt_fragments(context) == initial

    repository.persona.display_name = "Pending name"
    repository.persona.language = "Pending language"
    repository.preferences.style_preference = "Pending style"
    assert actual.build_prompt_fragments(context) == initial
    assert portable.refresh_projection() == native.refresh_projection()
    pinned = resident_fragments(expected.build_prompt_fragments(context))
    candidate = resident_fragments(expected.build_prompt_fragments(refresh_context))
    assert pinned[0] == initial[0] and "Pending language" in pinned[1].content
    assert "Pending name" in candidate[0].content
    # The candidate is detached: asking for a compact refresh does not
    # replace the pinned startup identity.
    with monkeypatch.context() as scoped:
        def forbidden(*args, **kwargs):
            pytest.fail("native prompt used the Python identity projection")
        scoped.setattr(native, "get_persona", forbidden)
        scoped.setattr(native, "get_preferences", forbidden)
        scoped.setattr(owner, "read", forbidden)
        scoped.setattr(repository, "get_persona", forbidden)
        scoped.setattr(repository, "get_user_preferences", forbidden)
        assert actual.build_prompt_fragments(refresh_context) == candidate
        assert actual.build_prompt_fragments(context) == pinned
        assert IdentityPromptFragmentProvider(native).build_prompt_fragments(context) == candidate

    # Preserve missing-persona/preferences behavior and distinguish a loaded
    # empty snapshot from an uninitialized owner.
    for persona, preferences in ((None, repository.preferences), (repository.persona, None), (None, None)):
        repository.persona, repository.preferences = persona, preferences
        assert portable.refresh_projection() == native.refresh_projection()
        assert actual.build_prompt_fragments(context) == resident_fragments(expected.build_prompt_fragments(context))
        assert actual.build_prompt_fragments(refresh_context) == resident_fragments(expected.build_prompt_fragments(refresh_context))
    assert owner.ready()


def test_native_identity_publication_refusal_preserves_current_projection(native_module):
    binding = native_module.IdentityProjection(1)
    initial = (("default", "Name", "zh", None, None, ("truth",)),
               ("default", None, None, (("a", "1", "1"),)))
    assert binding.publish(initial) == PublishCode.OK
    duplicate = (initial[0], ("default", None, None, (("a", "1", "1"), ("a", "2", "2"))))
    assert binding.publish(duplicate) == PublishCode.DUPLICATE_PREFERENCE
    assert binding.read() == initial
    published = binding.prompt(("", True))
    assert published == (
        "You are Name, a persistent personal AI assistant.\n\n- truth",
        "Language: zh\n\nUser preferences:\n- a: 1",
    )
    invalid = native_module.IdentityProjection(2)
    assert invalid.publish(initial) == PublishCode.UNSUPPORTED_VERSION
    assert not invalid.ready()
