"""Pin the resident wording delta from the frozen Python identity fixtures."""
from dataclasses import replace

from pal.shared.prompting import PromptFragment


_DEFAULTS = (
    "- Never fabricate facts, memory, or runtime state.\n"
    "- If completion is uncertain, treat it as unconfirmed.\n"
    "- Verify before claiming success or repeating an action."
)
_POLICIES = {
    _DEFAULTS: "",  # The resident includes the common rules in core_policies.
    "- truth\n- verify": "\n\n- truth\n- verify",
}


def resident_fragments(portable: list[PromptFragment]) -> list[PromptFragment]:
    """Translate only the reviewed headings, retaining values, metadata and order."""
    expected = []
    for fragment in portable:
        if fragment.section == "identity":
            name, separator, rules = fragment.content.partition("\nCore policy:\n")
            assert name.startswith("Name: ") and separator
            content = f"You are {name.removeprefix('Name: ')}, a persistent personal AI assistant." + _POLICIES[rules]
        else:
            assert fragment.section == "persona"
            head, separator, values = fragment.content.partition("User preferences:")
            content = head.replace("\nVibe: ", "\nPersonality: ").replace("\nStyle: ", "\nCommunication style: ")
            if head and separator:
                content += "\n"
            content += separator + values
        expected.append(replace(fragment, content=content))
    return expected
