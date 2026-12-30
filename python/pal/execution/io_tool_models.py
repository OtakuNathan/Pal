"""File and shell schemas shared by the execution facade and legacy catalogue."""
from __future__ import annotations

from typing import Any, Literal

from pydantic import ConfigDict, Field, create_model, model_validator

from pal.execution.targets import ExecutionTarget, TARGET_DESCRIPTION
from pal.execution.tool_facade import StrictToolModel, StructuredToolOutput

# Shared model-facing wording for the privileged command option; the built-in
# local shell declares it for tool-surface parity and rejects sudo=true.
PRIVILEGED_COMMAND_DESCRIPTION = (
    "Request one privileged command with human approval; requires tty=false. "
    "Put the command itself in cmd, without a sudo prefix. Approval does not guarantee execution success."
)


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
    old_string: str = Field(..., description="Exact current text including whitespace. Include enough context for a unique match.")
    new_string: str = Field(..., description="Replacement text; must differ from old_string. Empty deletes the match.")
    replace_all: bool = Field(False, description="Replace every occurrence of this item's old_string.")
    line_hint: int | None = Field(None, ge=1, le=9223372036854775807, description="Optional approximate 1-based line for recovery. Never selects among duplicate matches.")


ExecutionFileCapabilitiesFileCapabilityMixinEditInput = _strict_model(
    'ExecutionFileCapabilitiesFileCapabilityMixinEditInput',
    {
        'target': (ExecutionTarget, Field(0, description=TARGET_DESCRIPTION)),
        'file_path': (str, Field(..., description='UTF-8 file to edit on the selected target.')),
        'edits': (list[FileEditItem], Field(..., min_length=1, description='Replacements matched against the same current file. No prior read_file call required. Valid items apply; failed or overlapping items are reported without applying them.')),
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
        'file_path': (str, Field(None, description='Optional file path to check against the file visibility cache.')),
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

SHELL_OUTPUT_DEFAULT = 8192
SHELL_OUTPUT_CAP = 40000


# Shell input contract matching the pal-shell-native run_shell declaration.
class ShellCommandInput(StrictToolModel):
    model_config = ConfigDict(strict=True, extra="forbid", json_schema_extra={"allOf": [{
        "if": {"required": ["stdin"], "properties": {"stdin": {"type": "string"}}},
        "then": {"properties": {"tty": {"const": False}}},
    }]})

    cmd: str = Field(min_length=1)
    max_output_chars: int = Field(
        default=SHELL_OUTPUT_DEFAULT, gt=0, strict=True,
        description="Combined output preview in Unicode characters (default 8192, capped at 40000). "
                    "Use less for targeted searches or more for detailed logs. Sessions inherit this budget. "
                    "Read truncated output with read_result_snapshot.",
    )
    stdin: str | None = Field(
        default=None,
        description="Optional literal UTF-8 standard input, followed by EOF. No newline is added. Omit or null means no supplied input. Requires tty=false; use this for scripts instead of a heredoc.",
    )
    cwd: str = Field(default="", description="Working directory on the execution target; ~ expands to that account’s home.")
    tty: bool = Field(default=False, description="Use an interactive terminal for live input. Requires session support.")
    wait_ms: int | None = Field(
        default=None, ge=0, le=300000,
        description="Enhanced shell only. Initial wait before returning a session (default 300000 ms, 1000 for PTY). Does not stop the command.",
    )
    timeout_ms: int | None = Field(
        default=None, ge=1, le=2147483647,
        description="Hard execution deadline in ms. Optional for enhanced shell. Basic shell defaults to 120000 and accepts at most 600000.",
    )

    @model_validator(mode="after")
    def validate_stdin(self):
        if self.stdin is not None:
            try:
                self.stdin.encode("utf-8")
            except UnicodeEncodeError as exc:
                raise ValueError("stdin must be valid UTF-8 text") from exc
            if self.tty:
                raise ValueError("stdin requires tty=false")
        return self


class ExecutionShellExecShellExecCapabilityMixinShellInput(ShellCommandInput):
    target: ExecutionTarget = Field(default=0, description=TARGET_DESCRIPTION)
    sudo: bool = Field(default=False, description=PRIVILEGED_COMMAND_DESCRIPTION)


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
