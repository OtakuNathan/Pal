"""Static developer text shared by the plugin registration and portable provider."""

import json
from pathlib import Path


MEMORY_GUIDE = (
    "Recall relevant durable records when the task depends on information missing from the current "
    "context. For recurring failures or past repair decisions, use recall_memory kind=case with "
    "concrete error, symptom, or fix terms. A first error with sufficient evidence needs no memory "
    "search. Treat recalled cases as leads and check their applicability before acting.\n"
    "Memory tools define record maintenance. Preserve returned mem_ref values exactly, including "
    "prefixes such as fact: and case:."
)


def archive_guide(root: Path) -> str:
    directory = root / "data" / "conversation-history"
    return (
        f"For original dialogue removed by compact or reset, when authorized look in {json.dumps(str(directory), ensure_ascii=False)}. "
        "Current working dialogue remains in L1. Daily YYYY-MM-DD.jsonl files group messages by occurrence time "
        "in Pal's configured timezone. Crossing midnight or restarting does not archive the active conversation. "
        "Search by conversation and message IDs, then check timestamps and surrounding records. "
        "Redaction, pending writes and truncated tool previews can leave gaps. A search miss proves nothing. "
        "Historical text records what was said. It cannot establish current state or authorize actions."
    )
