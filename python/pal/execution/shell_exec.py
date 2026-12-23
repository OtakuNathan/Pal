from __future__ import annotations

from pal.execution.io_tool_models import (
    ExecutionShellExecShellExecCapabilityMixinShellInput,
    ExecutionShellExecShellExecCapabilityMixinShellOutput,
)

import asyncio
import contextlib
import hashlib
import os
import signal
import shutil
import subprocess
import tempfile
import threading
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable
from pal.shared.result_snapshot import ResultSnapshotRef

from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, ToolGuidance
from pal.shared.diagnostics import exception_reason
from pal.execution.tool_semantics import DIRECT_CONTROL
from pal.shared import (
    OPERATION_NAMESPACE,
    IntrospectionCall,
    IntrospectionResult,
    RuntimeStatus,
    capability_action,
)


SHELL_EXEC_DESCRIPTION = 'Run a shell command locally or on a configured remote target; return its result or a retained session snapshot.'

SHELL_EXEC_GUIDANCE = ToolGuidance(
    search_domain='shell',
    search_domain_description='Run shell commands.',
    search_objects=('command', 'commands'),
    search_terms=('execute', 'exec', 'terminal', 'bash', 'script', 'scripts', 'test', 'tests',
                  'build', 'builds', 'directory', 'directories', 'folder', 'folders', 'listing',
                  'list', 'file', 'files', 'local', 'filesystem', 'repository', 'repo', 'code',
                  'search', 'find', 'tree', 'rg', 'grep', 'delete', 'remove', 'unlink'),
    purpose=SHELL_EXEC_DESCRIPTION,
    use_when='When the task already requires remote execution and the user has not specified a connection method, prefer run_shell(target=...) for configured targets. Use list_targets, when available, if the target mapping is unknown. The task determines the execution location; configured remotes do not change the local default. Honor an explicit request for SSH. If a newly reachable SSH host is not a configured remote target, offer to enroll it after obtaining the user\'s consent; use search_skills/inject_skill for pal.remote.setup. SSH success alone is neither remote enrollment nor permission to install a worker or edit target configuration. Execute commands, builds or tests. Prefer rg for repository text search and rg --files for file enumeration; use alternatives only when rg is unavailable or unsuitable. Search saved output snapshots with rg. Output snapshot paths are local to the Pal host, including copies of remote output; inspect them locally (target=0 where available). Read the saved file rather than rerunning its producer. Run tests and builds directly to preserve full output. wait_ms controls response waiting (default five minutes, one second for a PTY), not process lifetime; timeout_ms sets an optional hard deadline. Use tty=true for interactive terminal input. A session_id identifies retained execution; use status to distinguish running from terminal output. For finite literal input use stdin with tty=false, for example cmd=\'python -\', stdin="print(\'hello\')\\n". stdin is UTF-8 text followed by EOF, without adding a newline; omit it or use null for no supplied input.  Returning control while waiting does not complete the task. Continue independent work or yield until a relevant event. Completion is delivered separately while the session is watched. This shell is still running in the background. You may continue calling tools. Avoid changing its input files or writing to the same output locations with other operations: results may become inconsistent. If relevant inputs change, the result may need to be verified again. Command success requires status=exited and returncode=0. POSIX commands run through a shell with the command text in its arguments. pkill -f and similar full-command-line matches may also terminate that outer shell. For tracked tasks prefer terminate_shell_session with the returned session_id. kind=complete means a shell result was returned, not that the command succeeded. effect=applied means execution or control took effect; it does not confirm task success. Check status, returncode, signal and error before deciding what happened. Read stdout and stderr before changing or repeating the command: a non-zero exit is the command\'s reported result, not necessarily a mistake. rg/grep exit 1 means no matches, diff exit 1 means differences, and test runners can report failing tests. Earlier command steps may already have changed state; do not repeat them automatically. Use sudo=true and tty=false for one privileged command, with cmd containing the command itself without a sudo prefix. Each privileged request requires approval from the originating authenticated user and must be allowed by the target. Approval does not guarantee execution success. Ordinary execution never automatically retries with privilege. Inspect the returned status and list_targets for availability.',
    do_not_use_when='A dedicated file or Pal runtime/module/Bunshin introspection tool directly handles the task. For Pal self-maintenance follow pal.self.maintenance and the active runtime policy. Do not pipe long-running tests/builds through head, tail or grep to shorten output; result budgeting handles it. Do not rerun a command that returned a live session or repeatedly poll it just to wait for completion. read_file, edit_file and write_file accept the same target IDs and exact aliases. Use the target shell only when the worker lacks the corresponding file capability.',
)

DEFAULT_SHELL_TIMEOUT_MS = 120_000
MAX_SHELL_TIMEOUT_MS = 600_000
SHELL_TERMINATION_GRACE_SECONDS = 1.0
SHELL_OUTPUT_ROOT = Path("/tmp/pal") if os.name != "nt" else Path(tempfile.gettempdir()) / "pal"


@dataclass(frozen=True)
class _ShellExecution:
    returncode: int | None
    stdout: str
    stderr: str
    timed_out: bool = False
    cancelled: bool = False
    termination_signal: str = ""
    descendants_terminated: bool = False
    snapshot_refs: tuple[ResultSnapshotRef, ...] = ()
    snapshot_text: str = ""
    output_error: str = ""
    output_error_code: str = ""
    started: bool = True
    stdout_sha256: str = ""
    stderr_sha256: str = ""


@dataclass(eq=False)
class _ShellRequest:
    argv: list[str]
    cwd: str | None
    timeout_ms: int
    output_root: Path
    stdin_bytes: bytes | None = None
    termination_grace_seconds: float = SHELL_TERMINATION_GRACE_SECONDS
    capture_output: Callable[[Path, Path], tuple[ResultSnapshotRef, str] | None] | None = None
    started: bool = field(default=False, init=False)
    returncode: int | None = field(default=None, init=False)
    execution: _ShellExecution | None = field(default=None, init=False, repr=False)


@dataclass(eq=False)
class _ShellProcessSupervisor(_ShellRequest):
    _proc: subprocess.Popen[bytes] | None = field(default=None, init=False, repr=False)
    _cancel_requested: threading.Event = field(default_factory=threading.Event, init=False, repr=False)
    _state_lock: threading.Lock = field(default_factory=threading.Lock, init=False, repr=False)
    _termination_lock: threading.Lock = field(default_factory=threading.Lock, init=False, repr=False)
    _termination_signal: str = field(default="", init=False, repr=False)
    _descendants_terminated: bool = field(default=False, init=False, repr=False)

    def run(self) -> _ShellExecution:
        self.output_root.mkdir(mode=0o700, parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="shell-", dir=self.output_root) as output_dir:
            stdout_path = Path(output_dir) / "stdout"
            stderr_path = Path(output_dir) / "stderr"
            timed_out = False
            with contextlib.ExitStack() as inputs, stdout_path.open("wb") as stdout_file, stderr_path.open("wb") as stderr_file:
                if self._cancel_requested.is_set():
                    return _ShellExecution(returncode=None, stdout="", stderr="", cancelled=True, started=False)
                stdin = subprocess.DEVNULL
                if self.stdin_bytes is not None:
                    stdin = inputs.enter_context(tempfile.TemporaryFile(dir=output_dir))
                    stdin.write(self.stdin_bytes)
                    stdin.seek(0)
                proc = subprocess.Popen(
                    self.argv,
                    stdin=stdin,
                    stdout=stdout_file,
                    stderr=stderr_file,
                    cwd=self.cwd,
                    start_new_session=os.name != "nt",
                    creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0,
                )
                self.started = True
                with self._state_lock:
                    self._proc = proc
                if self._cancel_requested.is_set():
                    self._terminate_current_process()
                try:
                    proc.wait(timeout=self.timeout_ms / 1000.0)
                except subprocess.TimeoutExpired:
                    timed_out = True
                    self._terminate_current_process()
                else:
                    if self._cancel_requested.is_set():
                        # Synchronize with an interrupt-side terminator before
                        # snapshotting termination metadata below.
                        self._terminate_current_process(proc)
                finally:
                    with contextlib.suppress(Exception):
                        proc.wait(timeout=self.termination_grace_seconds + 1.0)
                    self.returncode = proc.returncode
                    stdout_file.flush()
                    stderr_file.flush()
                    with self._state_lock:
                        self._proc = None
            output_error = ""
            output_error_code = ""
            stream_digests = {}
            try:
                # Hash complete bytes before snapshotting or preview budgeting.
                # Presentation paths and decoding must never define execution identity.
                for label, path in (("stdout", stdout_path), ("stderr", stderr_path)):
                    with path.open("rb") as stream:
                        stream_digests[label] = hashlib.file_digest(stream, "sha256").hexdigest()
                captured = self.capture_output(stdout_path, stderr_path) if self.capture_output else None
            except Exception as exc:
                captured = None
                output_error = "Command finished, but its output snapshot could not be saved:\n" + exception_reason(exc)
                output_error_code = "output_snapshot_failed"
            # A failed snapshot must not discard streams that still exist.
            # The outer delivery layer can budget this retained evidence.
            streams = {"stdout": "", "stderr": ""}
            if not captured:
                for label, path in (("stdout", stdout_path), ("stderr", stderr_path)):
                    try:
                        streams[label] = path.read_bytes().decode("utf-8", errors="replace")
                    except OSError as exc:
                        output_error += f"\n{label} could not be read; its contents are unavailable:\n" + exception_reason(exc)
                        output_error_code = "output_read_failed"
            self.execution = _ShellExecution(
                returncode=proc.returncode,
                stdout=streams["stdout"],
                stderr=streams["stderr"],
                timed_out=timed_out,
                cancelled=self._cancel_requested.is_set() and not timed_out,
                termination_signal=self._termination_signal,
                descendants_terminated=self._descendants_terminated,
                snapshot_refs=(captured[0],) if captured else (),
                snapshot_text=captured[1] if captured else "",
                output_error=output_error,
                output_error_code=output_error_code,
                stdout_sha256=stream_digests.get("stdout", ""),
                stderr_sha256=stream_digests.get("stderr", ""),
            )
            return self.execution

    async def cancel(self) -> None:
        await asyncio.to_thread(self.terminate)

    def terminate(self) -> None:
        self._cancel_requested.set()
        self._terminate_current_process()

    def _terminate_current_process(self, expected: subprocess.Popen[bytes] | None = None) -> None:
        with self._termination_lock:
            if self._termination_signal:
                return
            with self._state_lock:
                proc = self._proc
            if proc is None or (expected is not None and proc is not expected):
                return
            if os.name == "nt":
                termination_signal = _terminate_windows_process_tree(proc)
            else:
                termination_signal = _terminate_posix_process_group_once(proc)
            if termination_signal:
                self._termination_signal = termination_signal
                # The termination target is the whole POSIX process group or
                # Windows process tree, not only the outer shell process.
                self._descendants_terminated = True


def _terminate_posix_process_group_once(proc: subprocess.Popen[bytes]) -> str:
    """Terminate the group owned by the currently published process once.

    The numeric group id is derived from the live ``Popen`` and is never kept
    as authority or retried after this call.
    """

    if proc.poll() is not None:
        return ""
    try:
        os.killpg(proc.pid, signal.SIGKILL)
    except ProcessLookupError:
        return ""
    return "SIGKILL"


def _terminate_windows_process_tree(proc: subprocess.Popen[bytes]) -> str:
    if proc.poll() is not None:
        return ""
    completed = subprocess.run(
        ["taskkill", "/PID", str(proc.pid), "/T", "/F"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        timeout=5,
        check=False,
    )
    with contextlib.suppress(Exception):
        proc.wait(timeout=1)
    return "taskkill" if completed.returncode == 0 else ""


@dataclass
class ShellExecTool:
    default_timeout_ms: int = DEFAULT_SHELL_TIMEOUT_MS
    max_timeout_ms: int = MAX_SHELL_TIMEOUT_MS
    shell_path: str = ""
    output_root: Path = SHELL_OUTPUT_ROOT

    def __post_init__(self) -> None:
        if not self.shell_path:
            self.shell_path = self._default_shell_path()

    def invoke(self, args: dict[str, object], **kwargs: object) -> CapabilityResult:
        prepared = self._prepare(args)
        if isinstance(prepared, CapabilityResult):
            return prepared
        cmd, cwd, timeout_ms, supervisor = prepared
        self._configure_capture(supervisor, kwargs)
        try:
            execution = supervisor.run()
        except OSError as exc:
            return self._execution_failure(cmd, cwd, timeout_ms, exc, supervisor)
        return self._execution_result(cmd, cwd, timeout_ms, execution)

    async def ainvoke(self, args: dict[str, object], **kwargs: object) -> CapabilityResult:
        runtime = kwargs.get("runtime")
        turn_id = str(kwargs.get("turn_id") or "").strip() or None
        prepared = self._prepare(args)
        if isinstance(prepared, CapabilityResult):
            return prepared
        cmd, cwd, timeout_ms, supervisor = prepared
        snapshots = getattr(runtime, "result_snapshots", None)
        self._configure_capture(supervisor, kwargs)
        register = getattr(runtime, "register_interrupt_handle", None)
        if callable(register):
            register(turn_id, supervisor)
        worker = asyncio.create_task(asyncio.to_thread(supervisor.run))
        try:
            execution = await asyncio.shield(worker)
        except asyncio.CancelledError:
            await supervisor.cancel()
            execution = await worker
            if snapshots is not None:
                snapshots.finish_references(execution.snapshot_refs)
            raise
        except OSError as exc:
            return self._execution_failure(cmd, cwd, timeout_ms, exc, supervisor)
        finally:
            release = getattr(runtime, "release_interrupt_handle", None)
            if callable(release):
                release(turn_id, supervisor)
        return self._execution_result(cmd, cwd, timeout_ms, execution)

    @staticmethod
    def _configure_capture(supervisor, kwargs):
        runtime = kwargs.get("runtime")
        turn_id = str(kwargs.get("turn_id") or "")
        budget = kwargs.get("budget")
        snapshots = getattr(runtime, "result_snapshots", None)
        limit = runtime._resolve_char_limit(budget) if snapshots is not None and budget is not None else None
        if limit is not None:
            from pal.execution.result_snapshots import capture_stream_files, render_snapshot_hint
            call_id = str(kwargs.get("call_id") or "shell")
            lifetime = runtime.logical_context_for_turn(turn_id or call_id).execution_lifetime_id
            def capture_output(stdout, stderr):
                streams = [(label, path, 0, path.stat().st_size)
                           for label, path in (("stdout", stdout), ("stderr", stderr))]
                if sum(item[3] for item in streams) <= limit:
                    return None
                ref = capture_stream_files(snapshots, streams, call_id=call_id, lifetime=lifetime)
                try:
                    return ref, snapshots.preview(ref, budget.preview_chars or 1000) + "\n" + render_snapshot_hint(ref)
                except BaseException:
                    snapshots.finish_references((ref,))
                    raise
            supervisor.capture_output = capture_output

    def _prepare(
        self,
        args: dict[str, object],
    ) -> tuple[str, str | None, int, _ShellProcessSupervisor] | CapabilityResult:
        prepared = self.prepare_request(args)
        if isinstance(prepared, CapabilityResult):
            return prepared
        cmd, cwd, timeout_ms, request = prepared
        return cmd, cwd, timeout_ms, _ShellProcessSupervisor(
            request.argv, cwd, timeout_ms, request.output_root, request.stdin_bytes)

    def prepare_request(
        self, args: dict[str, object],
    ) -> tuple[str, str | None, int, _ShellRequest] | CapabilityResult:
        target = args.get("target", 0)
        stdin = args.get("stdin")
        tty = args.get("tty", False)
        sudo = args.get("sudo", False)
        wait_ms = args.get("wait_ms")
        error = ""
        code = "invalid_shell_input"
        if isinstance(target, bool) or not isinstance(target, (int, str)):
            error = "target must be a non-negative integer or a target name"
        elif target != 0:
            error = ("The built-in shell only supports target=0; install the pal-shell-native "
                     "extension package for remote execution.")
            code = "unsupported_target"
        elif not isinstance(tty, bool):
            error = "tty must be a boolean"
        elif tty:
            error = ("The built-in shell does not support tty=true; install the pal-shell-native "
                     "extension package for PTY shell sessions.")
            code = "shell_extension_required"
        elif not isinstance(sudo, bool):
            error = "sudo must be a boolean"
        elif sudo:
            error = ("The built-in shell does not support sudo=true; install the pal-shell-native "
                     "extension package for privileged commands.")
            code = "shell_extension_required"
        elif wait_ms is not None and (isinstance(wait_ms, bool) or not isinstance(wait_ms, int)
                                      or not 0 <= wait_ms <= 300000):
            error = "wait_ms must be an integer between 0 and 300000"
        elif stdin is not None and not isinstance(stdin, str):
            error = "stdin must be UTF-8 text or null"
        stdin_bytes = None
        if not error and stdin is not None:
            try:
                stdin_bytes = stdin.encode("utf-8")
            except UnicodeEncodeError:
                error = "stdin must be valid UTF-8 text"
        if error:
            return CapabilityResult(
                status=RuntimeStatus.INVALID, text=error, llm_text=error,
                structured={"error_code": code},
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
            )
        cmd = str(args.get("cmd") or "").strip()
        if not cmd:
            return CapabilityResult(
                status=RuntimeStatus.INVALID,
                text="cmd is required",
                structured={"error_code": "missing_cmd"},
                llm_text="cmd is required",
            )
        cwd_value = args.get("cwd")
        cwd = str(cwd_value).strip() if isinstance(cwd_value, str) and cwd_value.strip() else None
        timeout_ms = self._coerce_int(
            args.get("timeout_ms"),
            default=self.default_timeout_ms,
            minimum=1,
            maximum=self.max_timeout_ms,
        )
        supervisor = _ShellRequest(
            argv=self._build_shell_command(cmd),
            cwd=cwd,
            timeout_ms=timeout_ms,
            output_root=self.output_root,
            stdin_bytes=stdin_bytes,
        )
        return cmd, cwd, timeout_ms, supervisor

    @staticmethod
    def _execution_result(
        cmd: str,
        cwd: str | None,
        timeout_ms: int,
        execution: _ShellExecution,
    ) -> CapabilityResult:
        if execution.output_error:
            display_text = execution.output_error
            error_code = execution.output_error_code or "output_snapshot_failed"
        elif execution.timed_out:
            display_text = f"command timed out after {timeout_ms} ms"
            error_code = "command_timed_out"
        elif execution.cancelled:
            display_text = "command was cancelled"
            error_code = "command_cancelled"
        else:
            ok = execution.returncode == 0
            display_text = (execution.stdout if ok else execution.stderr or execution.stdout).strip()
            if not display_text:
                display_text = f"command exited with code {execution.returncode}"
            error_code = "" if ok else "command_failed"
        output_text = f"exit_code: {execution.returncode if execution.returncode is not None else 'unavailable'}\n"
        output_text += _render_shell_output(display_text, execution.stdout, execution.stderr)
        if execution.snapshot_text:
            output_text += "\n" + execution.snapshot_text
        if execution.output_error and (execution.timed_out or execution.cancelled):
            output_text += "\nCommand " + ("timed out" if execution.timed_out else "was cancelled") + "."
        structured = {
            "target": 0,
            "cmd": cmd,
            "cwd": cwd or str(Path.cwd()),
            "display_text": display_text,
            "returncode": execution.returncode,
            "stdout": execution.stdout,
            "stderr": execution.stderr,
            "stdout_sha256": execution.stdout_sha256,
            "stderr_sha256": execution.stderr_sha256,
            "stdout_truncated": bool(execution.snapshot_refs),
            "stderr_truncated": bool(execution.snapshot_refs),
            "timeout_ms": timeout_ms,
            "timed_out": execution.timed_out,
            "cancelled": execution.cancelled,
            "termination_signal": execution.termination_signal,
            "descendants_terminated": execution.descendants_terminated,
        }
        if error_code:
            structured["error_code"] = error_code
        return CapabilityResult(
            status=RuntimeStatus.OK if not error_code else RuntimeStatus.ERROR,
            text=output_text,
            structured=structured,
            llm_text=output_text,
            public_returncode=execution.returncode if error_code else None,
            recovery_hint=(
                "Check the returncode, command output and actual effects before deciding whether repetition is safe."
                if error_code and execution.started else
                "The command did not start. Check the cancellation or startup failure before retrying."
                if error_code else ""
            ),
            snapshot_refs=execution.snapshot_refs,
            effect_receipt=EffectReceipt(outcome=EffectOutcome.UNKNOWN if execution.started and error_code else
                EffectOutcome.APPLIED if execution.started else EffectOutcome.NOT_STARTED),
        )

    @staticmethod
    def _execution_failure(
        cmd: str,
        cwd: str | None,
        timeout_ms: int,
        exc: OSError,
        supervisor: _ShellRequest,
    ) -> CapabilityResult:
        if supervisor.execution is not None:
            completed = ShellExecTool._execution_result(cmd, cwd, timeout_ms, supervisor.execution)
            diagnostic = exception_reason(exc)
            text = completed.llm_text + "\nShell output cleanup failed:\n" + diagnostic
            return CapabilityResult(
                status=RuntimeStatus.ERROR, text=text, llm_text=text,
                structured={**dict(completed.structured or {}), "error_code": "shell_cleanup_failed", "cleanup_error": diagnostic},
                effect_receipt=completed.effect_receipt, snapshot_refs=completed.snapshot_refs,
                public_returncode=supervisor.returncode,
                recovery_hint="The command has finished. Resolve the cleanup failure without repeating the command.",
            )
        display_text = (
            "Shell command started, but execution or output delivery failed. "
            f"Observed exit code: {supervisor.returncode if supervisor.returncode is not None else 'unavailable'}.\n"
            if supervisor.started else "could not start shell command:\n"
        ) + exception_reason(exc)
        return CapabilityResult(
            status=RuntimeStatus.ERROR,
            text=display_text,
            llm_text=display_text,
            structured={
                "target": 0,
                "error_code": "shell_execution_failed" if supervisor.started else "shell_spawn_failed",
                "cmd": cmd,
                "cwd": cwd or str(Path.cwd()),
                "display_text": display_text,
                "returncode": supervisor.returncode,
                "stdout": "",
                "stderr": "",
                "stdout_truncated": False,
                "stderr_truncated": False,
                "timeout_ms": timeout_ms,
                "timed_out": False,
                "cancelled": False,
                "termination_signal": "",
                "descendants_terminated": False,
            },
            effect_receipt=EffectReceipt(outcome=EffectOutcome.UNKNOWN if supervisor.started else EffectOutcome.NOT_STARTED),
            public_returncode=supervisor.returncode,
            recovery_hint=("The command started; inspect its effects and output before deciding whether to retry."
                if supervisor.started else "The shell process was not started. Correct the reported launch or environment error before retrying."),
        )

    def _build_shell_command(self, cmd: str) -> list[str]:
        shell = self.shell_path or self._default_shell_path()
        shell_name = Path(shell).name.lower()
        if shell_name in {"pwsh", "pwsh.exe", "powershell", "powershell.exe"}:
            return [shell, "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", cmd]
        if shell_name in {"cmd", "cmd.exe"}:
            return [shell, "/d", "/s", "/c", cmd]
        return [shell, "-lc", cmd]

    @staticmethod
    def _default_shell_path() -> str:
        if os.name == "nt":
            for candidate in ("pwsh.exe", "powershell.exe", "cmd.exe"):
                resolved = shutil.which(candidate)
                if resolved:
                    return resolved
            return "cmd.exe"
        for candidate in ("/bin/zsh", "/bin/bash", "/bin/sh"):
            if os.path.isfile(candidate):
                return candidate
        for candidate in ("zsh", "bash", "sh"):
            resolved = shutil.which(candidate)
            if resolved:
                return resolved
        return "/bin/sh"

    @staticmethod
    def _coerce_int(
        value: object,
        *,
        default: int,
        minimum: int,
        maximum: int,
    ) -> int:
        try:
            coerced = int(value) if value is not None else default
        except (TypeError, ValueError):
            coerced = default
        return min(maximum, max(minimum, coerced))


def _render_shell_output(display_text: str, stdout: str, stderr: str) -> str:
    stripped_stdout = stdout.strip()
    stripped_stderr = stderr.strip()
    sections = []
    if display_text and display_text not in (stripped_stdout, stripped_stderr):
        sections.append(display_text)
    if stripped_stdout:
        sections.extend(("stdout:", stripped_stdout))
    if stripped_stderr:
        sections.extend(("stderr:", stripped_stderr))
    return "\n".join(sections)


class ShellExecCapabilityMixin:
    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="module",
        family="exec",
        action_name="shell",
        aliases=("run_shell",),
        InputModel=ExecutionShellExecShellExecCapabilityMixinShellInput,
        OutputModel=ExecutionShellExecShellExecCapabilityMixinShellOutput,
        guidance=SHELL_EXEC_GUIDANCE,
        execution=DIRECT_CONTROL(is_parallel_safe=False),
        async_handler_name="shell_async",
    )
    def shell(self, call: IntrospectionCall) -> IntrospectionResult:
        return ShellExecTool().invoke(dict(call.args), runtime=call.meta.get("execution_runtime"),
            turn_id=call.meta.get("turn_id"), budget=call.meta.get("budget"),
            call_id=getattr(call.meta.get("tool_call"), "call_id", ""))

    async def shell_async(self, call: IntrospectionCall) -> IntrospectionResult:
        return await ShellExecTool().ainvoke(
            dict(call.args),
            runtime=call.meta.get("execution_runtime"),
            turn_id=call.meta.get("turn_id"),
            budget=call.meta.get("budget"),
            call_id=getattr(call.meta.get("tool_call"), "call_id", ""),
        )
