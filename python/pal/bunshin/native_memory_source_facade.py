"""Passive, producer-owned source observation for an authorized human review.

The resident owns review authorization and the producer owns source lineage.
This language edge does not create a Manager, start a role, open its database,
retry, or select a compatibility implementation.
"""
import logging
from pathlib import Path

from pal.bunshin.ipc import BunshinManagerClient
from pal.bunshin.memory_source import SourceCode, SourceStage

_log = logging.getLogger(__name__)
_FIELDS = {"contract", "code", "stage", "sqlite_code", "system_code"}
_REFUSED = {
    SourceCode.INVALID_SOURCE,
    SourceCode.MISSING_WORKFLOW,
    SourceCode.WORKFLOW_MISMATCH,
    SourceCode.MISSING_NODE,
    SourceCode.NODE_MISMATCH,
    SourceCode.STALE_NODE,
}


def review_source_facet(root: str, source_json: str) -> tuple[int, str]:
    """Return only the typed observation, never the source or raw RPC error."""
    missing = (3, "Memory proposal producer verification unavailable.")
    try:
        receipt = BunshinManagerClient(Path(root), request_timeout_seconds=5.0).request_sync(
            "validate_memory_proposal_source_v1", {"source_json": source_json},
        )
        if set(receipt) != _FIELDS or any(type(value) is not int for value in receipt.values()):
            return missing
        if receipt["contract"] != 1:
            return missing
        code, stage = SourceCode(receipt["code"]), SourceStage(receipt["stage"])
    except Exception as error:
        _log.error("Memory proposal source verification failed (%s)", type(error).__name__)
        return missing
    if code is SourceCode.VALID:
        if receipt["sqlite_code"] or receipt["system_code"] or stage is not SourceStage.COMMIT:
            return missing
        return 0, ""
    return (2 if code in _REFUSED else 3), f"Memory proposal source observation: {code.name}/{stage.name}."
