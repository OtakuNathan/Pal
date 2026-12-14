"""Shared mutation contracts. Providers bind their own handlers."""
from pal.execution.memory_tool_models import (
    MemoryCapabilitiesMemoryIntrospectionProviderDeleteInput,
    MemoryCapabilitiesMemoryIntrospectionProviderUpdateInput,
    MemoryCapabilitiesMemoryIntrospectionProviderWriteInput,
)
from pal.execution.tool_facade import ToolGuidance
from pal.execution.tool_semantics import INDIRECT_EXTERNAL_WRITE
from pal.shared import OPERATION_NAMESPACE, capability_action


write_action = capability_action(
    namespace=OPERATION_NAMESPACE,
    scope="module",
    family="commit",
    action_name="write",
    guidance=ToolGuidance(
        search_objects=('memory', 'memories', 'record', 'records'),
        search_terms=('save', 'store', 'write', 'add',),
        purpose="Remember a new durable memory record.",
        use_when=(
            "Only when the user explicitly asks to remember/save, or states a clear durable fact/preference. "
            "For facts, preferences, project context, prior decisions. "
            "After fixing a bug or completing a debugging session with reusable lessons — write kind='case'. "
            "Remember creates a new record; semantic duplicates are handled by dreaming. "
            "If a corresponding record is already recalled, use update_memory to add, correct or supersede its information. "
            "Do not recall solely as a prerequisite for every new memory, or consolidate unrelated records speculatively."
        ),
        do_not_use_when=(
            "Not for current runtime state or external facts. "
            "Do not invent mem_ref values. Canonical conflicts require explicit update."
        ),
        failure_next_steps=(
            "Use summary for prompt-ready text and search_text for retrieval; mem_ref prefixes (fact:/case:) are "
            "part of the ref. If creation may have succeeded, reconcile with recall_memory using the candidate "
            "text before retrying so a duplicate record is not created."
        ),
    ),
    metadata={"omit_family_in_canonical": True, "native_function": True},
    InputModel=MemoryCapabilitiesMemoryIntrospectionProviderWriteInput,
    execution=INDIRECT_EXTERNAL_WRITE,
    aliases=("remember_memory",),
)

update_action = capability_action(
    namespace=OPERATION_NAMESPACE,
    scope="module",
    family="correct",
    action_name="update",
    guidance=ToolGuidance(
        search_objects=('memory', 'memories', 'record', 'records'),
        search_terms=('edit', 'modify', 'correct', 'replace', 'revise'),
        purpose="Replace an existing durable memory record's current content while retaining prior revisions.",
        use_when=(
            "Instead of remember_memory when a corresponding recalled record needs additional, corrected or superseding information. "
            "If it already contains all the candidate information, no write is needed; recalling alone does not require an update. "
            "Copy mem_ref exactly from recall_memory results, including prefixes like fact: or case:."
            " Supply content with the complete replacement memory; the backend updates both its current summary and retrieval/origin text together."
        ),
        do_not_use_when=(
            "Not for new memories (use remember_memory). "
            "Do not invent or shorten mem_ref values."
        ),
        failure_next_steps="Correct invalid input and copy mem_ref exactly from recall_memory. If the update outcome is uncertain, use recall_memory with that exact mem_ref and reconcile its current content before following any retry affordance.",
    ),
    metadata={"omit_family_in_canonical": True, "native_function": True},
    InputModel=MemoryCapabilitiesMemoryIntrospectionProviderUpdateInput,
    execution=INDIRECT_EXTERNAL_WRITE,
    aliases=("update_memory",),
)

delete_action = capability_action(
    namespace=OPERATION_NAMESPACE,
    scope="module",
    family="delete",
    action_name="delete",
    guidance=ToolGuidance(
        search_objects=('memory', 'memories', 'record', 'records'),
        search_terms=('delete', 'remove', 'erase',),
        purpose="Forget an existing durable memory record.",
        use_when=(
            "Only when the user explicitly asks to forget/delete a specific memory, or approves deleting a clearly invalid record. "
            "Copy mem_ref exactly from recall_memory results, including prefixes like fact: or case:."
        ),
        do_not_use_when=(
            "Do not invent or shorten mem_ref values."
        ),
        failure_next_steps="Correct invalid input and copy mem_ref exactly from recall_memory. If deletion may have succeeded, reconcile with recall_memory(mem_ref=<exact returned ref>) before following any retry affordance; do not issue a blind duplicate delete.",
    ),
    metadata={"omit_family_in_canonical": True, "native_function": True},
    InputModel=MemoryCapabilitiesMemoryIntrospectionProviderDeleteInput,
    execution=INDIRECT_EXTERNAL_WRITE,
    aliases=("forget_memory",),
)
