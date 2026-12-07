from __future__ import annotations

from dataclasses import dataclass, field

from pal.identity.contracts import IdentityServicePort
from pal.shared import PromptAssemblyContext, PromptFragment, PromptFragmentProvider


@dataclass
class IdentityPromptFragmentProvider(PromptFragmentProvider):
    service: IdentityServicePort
    provider_id: str = "identity.prompt.default"
    module_id: str = "identity"
    _system_identity_content: str = field(init=False, repr=False)
    _native: bool = field(init=False, repr=False)

    def __post_init__(self) -> None:
        self._native = bool(getattr(self.service, "native_prompt_supported", False))
        if self._native:
            self._system_identity_content, _ = self.service.native_prompt_projection("", refresh=True)
            return
        persona = self.service.get_persona()
        lines: list[str] = []
        if persona is not None:
            lines.append(f"Name: {persona.display_name}")
            if persona.core_policy:
                lines.append("Core policy:")
                lines.extend(f"- {item}" for item in persona.core_policy)
        self._system_identity_content = "\n".join(lines)

    def build_prompt_fragments(self, context: PromptAssemblyContext) -> list[PromptFragment]:
        if self._native:
            system, developer = self.service.native_prompt_projection(
                self._system_identity_content, refresh=bool(context.metadata.get("prompt_epoch_refresh")))
            return self._fragments(system, developer)
        persona = self.service.get_persona()
        preferences = self.service.get_preferences()
        persona_lines: list[str] = []
        if persona is not None:
            persona_lines.append(f"Language: {persona.language}")
            if persona.vibe:
                persona_lines.append(f"Vibe: {persona.vibe}")
            if persona.tone:
                persona_lines.append(f"Tone: {persona.tone}")
            if preferences is not None and preferences.style_preference:
                persona_lines.append(f"Style: {preferences.style_preference}")
        if preferences is not None and preferences.timezone:
            persona_lines.append(f"Timezone: {preferences.timezone}")
        if preferences is not None and preferences.preferences_blob:
            persona_lines.append("User preferences:")
            for key, value in sorted(preferences.preferences_blob.items()):
                rendered_value = str(value).strip()
                if rendered_value:
                    persona_lines.append(f"- {key}: {rendered_value}")
        system_identity_content = self._system_identity_content
        if context.metadata.get("prompt_epoch_refresh"):
            # The new compact epoch may consume the pending configuration.
            # This is only a candidate; Native L1 owns the committed value.
            lines = []
            if persona is not None:
                lines.append(f"Name: {persona.display_name}")
                if persona.core_policy:
                    lines.append("Core policy:")
                    lines.extend(f"- {item}" for item in persona.core_policy)
            system_identity_content = "\n".join(lines)
        return self._fragments(system_identity_content, "\n".join(persona_lines))

    @staticmethod
    def _fragments(system: str, developer: str) -> list[PromptFragment]:
        fragments: list[PromptFragment] = []
        if system:
            fragments.append(PromptFragment(
                section="identity",
                title="Pal Identity",
                content=system,
                priority=10,
                metadata={"prompt_target": "system"},
            ))
        if developer:
            fragments.append(PromptFragment(
                section="persona",
                title="Pal Persona Defaults",
                content=developer,
                priority=11,
                metadata={"prompt_target": "developer"},
            ))
        return fragments
