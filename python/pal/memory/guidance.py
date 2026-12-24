"""Static developer text shared by the plugin registration and portable provider."""

import json
from pathlib import Path


MEMORY_GUIDE = """Recall relevant long-term memory when the task depends on information
missing from the current context.

For recurring failures or past repair decisions, use recall_memory
with kind=case and concrete symptoms, errors or repair terms.
A first error with sufficient evidence needs no memory search.
Treat recalled cases as leads and check their applicability before acting.

Store durable facts, preferences and useful repair experience in memory.
Store reusable procedures in skills. Current runtime observations may become stale."""


def archive_guide(root: Path) -> str:
    directory = root / "data" / "conversation-history"
    return f"""For original dialogue removed by compaction or reset, consult the
conversation archives when authorized.

Archive directory: {json.dumps(str(directory), ensure_ascii=False)}

Daily YYYY-MM-DD.jsonl files group messages by occurrence time in the
configured timezone. Search by conversation and message identifiers,
then inspect timestamps and surrounding records.

Crossing midnight or restarting does not archive the active conversation.
Redaction, pending writes and truncated previews may leave gaps.
A search miss does not establish that an event never occurred."""
