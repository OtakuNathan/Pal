"""File and shell schemas shared by the execution facade and legacy catalogue."""
from __future__ import annotations

from typing import Any, Literal

from pydantic import Field, create_model

from pal.execution.targets import ExecutionTarget, TARGET_DESCRIPTION
from pal.execution.tool_facade import StrictToolModel, StructuredToolOutput


def _strict_model(name: str, fields: dict[str, tuple[Any, Any]]):
    if not fields and name.endswith("Output"):
        return StructuredToolOutput
    # The complete catalogue re-exports the IO classes at their original
    # qualified paths. Keep that identity for serializers and plugins.
    return create_model(name, __base__=StrictToolModel, __module__="pal.execution.generated_tool_models", **fields)


class FileReadRangeItem(StrictToolModel):
    offset: int = Field(1, description="1-based line number to start this block from. Defaults to 1.", ge=1)
    limit: int = Field(2000, description="Maximum number of lines to return for this block. Defaults to 2000.", ge=1)


ExecutionFileCapabilitiesFileCapabilityMixinReadInput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinReadInput',
    {
        'target': (ExecutionTarget, Field(0, description=TARGET_DESCRIPTION)),
        'file_path': (str, Field(..., description='Path to the file to read.')),
        'offset': (int, Field(None, description='1-based line number to start reading from. Defaults to 1. Ignored when ranges is set.', ge=1)),
        'limit': (int, Field(None, description='Maximum number of lines to return. Defaults to 2000. Ignored when ranges is set.', ge=1)),
        'ranges': (list[FileReadRangeItem], Field(None, min_length=1, description='Multiple line blocks of the same file to deliver in one call, like sed -n a,bp;c,dp. Each block renders independently with its own header and truncation marker. Prefer this over repeated single-range calls; covered blocks are marked unchanged instead of being re-delivered.')),
    },
)

ExecutionFileCapabilitiesFileCapabilityMixinReadOutput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinReadOutput',
    {
        'target': (int, Field(None)),
        'target_name': (str, Field(None)),
        'operation_id': (str, Field(None)),
        'file_path': (str, Field(None)),
        'content': (str, Field(None)),
        'start_line': (int, Field(None)),
        'end_line': (int, Field(None)),
        'total_lines': (int, Field(None)),
        'truncated': (bool, Field(None)),
        'full_view': (bool, Field(None)),
        'unchanged': (bool, Field(None)),
        'blocks': (list[dict], Field(None, description='Per-block delivery summary when ranges was used: start_line, end_line, truncated, unchanged.')),
        'encoding': (str, Field(None)),
        'utf8_bom': (bool, Field(None, description='True when the source begins with a UTF-8 byte-order mark. The marker is preserved but omitted from displayed line text.')),
        'error_code': (str, Field(None)),
    },
)

class FileEditItem(StrictToolModel):
    old_string: str = Field(..., description="Exact text in the original read snapshot.")
    new_string: str = Field(..., description="Replacement text; must differ from old_string. Empty deletes the match.")
    replace_all: bool = Field(False, description="Replace every occurrence of this item's old_string.")


ExecutionFileCapabilitiesFileCapabilityMixinEditInput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinEditInput',
    {
        'target': (ExecutionTarget, Field(0, description=TARGET_DESCRIPTION)),
        'file_path': (str, Field(..., description='UTF-8 file to edit on the selected target.')),
        'edits': (list[FileEditItem], Field(..., min_length=1, description='Replacements matched against one original read snapshot. Valid items apply; failed or overlapping items are reported without applying them.')),
    },
)

ExecutionFileCapabilitiesFileCapabilityMixinEditOutput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinEditOutput',
    {
        'target': (int, Field(None)),
        'target_name': (str, Field(None)),
        'operation_id': (str, Field(None)),
        'file_path': (str, Field(None)),
        'error_code': (str, Field(None)),
        'patch': (str, Field(None)),
        'match_count': (int, Field(None)),
        'edit_count': (int, Field(None)),
        'edit_index': (int, Field(None)),
        'conflicting_edit_index': (int, Field(None)),
        'applied_edit_indices': (list[int], Field(None)),
        'failed_edits': (list[dict[str, Any]], Field(None)),
    },
)

ExecutionFileCapabilitiesFileCapabilityMixinWriteInput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinWriteInput',
    {
        'target': (ExecutionTarget, Field(0, description=TARGET_DESCRIPTION)),
        'file_path': (str, Field(..., description='Path to create or overwrite.')),
        'content': (str, Field(..., description='Complete UTF-8 text content for the file.')),
    },
)

ExecutionFileCapabilitiesFileCapabilityMixinWriteOutput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinWriteOutput',
    {
        'target': (int, Field(None)),
        'target_name': (str, Field(None)),
        'operation_id': (str, Field(None)),
        'file_path': (str, Field(None)),
        'bytes_written': (int, Field(None)),
        'created': (bool, Field(None)),
        'operation': (Literal['create', 'update'], Field(None)),
        'patch': (str, Field(None)),
        'encoding': (str, Field(None)),
        'error_code': (str, Field(None)),
    },
)

ExecutionFileCapabilitiesFileCapabilityMixinDeleteInput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinDeleteInput',
    {
        'file_path': (str, Field(..., description='Path to delete. A symbolic link is removed itself; its target is preserved.')),
        'expected_sha256': (str, Field(None, description='Optional expected SHA-256 digest for a regular file. Deletion is rejected if the current bytes differ. Regular files only; omit for directories and symbolic links.')),
        'recursive': (bool, Field(False, description='Required for real directory deletion. Files and symbolic links do not require this.')),
    },
)

ExecutionFileCapabilitiesFileCapabilityMixinDeleteOutput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinDeleteOutput',
    {
        'file_path': (str, Field(None)),
        'deleted': (bool, Field(None)),
        'path_kind': (str, Field(None)),
        'recursive': (bool, Field(None)),
        'sha256': (str, Field(None)),
        'error_code': (str, Field(None)),
    },
)

ExecutionFileCapabilitiesFileCapabilityMixinStateInput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinStateInput',
    {
        'file_path': (str, Field(None, description='Optional file path to check against the read-before-edit cache.')),
    },
)

ExecutionFileCapabilitiesFileCapabilityMixinStateOutput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinStateOutput',
    {
        'cached_file_count': (int, Field(None)),
        'file_path': (str, Field(None)),
        'cached': (bool, Field(None)),
        'valid': (bool, Field(None)),
        'full_view': (bool, Field(None)),
        'content_length': (int, Field(None)),
    },
)

ExecutionShellExecShellExecCapabilityMixinShellInput = _strict_model(
    'ExecutionShellExecShellExecCapabilityMixinShellInput',
    {
        'cmd': (str, Field(..., description='Shell command to execute as one string. Pipelines and shell operators are accepted.')),
        'target': (ExecutionTarget, Field(0, description=TARGET_DESCRIPTION)),
        'stdin': (str | None, Field(None, description='Optional literal UTF-8 standard input. No newline is added; EOF follows the text. Omit or use null for no supplied input.')),
        'cwd': (str, Field(None, description='Optional working directory.')),
        'timeout_ms': (int, Field(None, description='Optional timeout in milliseconds. Defaults to 120000 and cannot exceed 600000.', ge=1, le=600000)),
    },
)

ExecutionShellExecShellExecCapabilityMixinShellOutput = _strict_model(
    'ExecutionShellExecShellExecCapabilityMixinShellOutput',
    {
        'target': (int, Field(None)),
        'cmd': (str, Field(None)),
        'cwd': (str, Field(None)),
        'returncode': (int, Field(None)),
        'stdout': (str, Field(None)),
        'stderr': (str, Field(None)),
        'stdout_truncated': (bool, Field(None)),
        'stderr_truncated': (bool, Field(None)),
        'stdout_sha256': (str, Field(None)),
        'stderr_sha256': (str, Field(None)),
        'timeout_ms': (int, Field(None)),
        'display_text': (str, Field(None)),
        'timed_out': (bool, Field(None)),
        'cancelled': (bool, Field(None)),
        'termination_signal': (str, Field(None)),
        'descendants_terminated': (bool, Field(None)),
    },
)
