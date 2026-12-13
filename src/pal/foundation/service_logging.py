from __future__ import annotations

import io
import logging
import os
import platform
import re
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory

from pal.foundation.log_paths import pal_log_path


PAL_SERVICE_LOG_SINK_ENV = "PAL_SERVICE_LOG_SINK"
PAL_SERVICE_LOG_TAG_ENV = "PAL_SERVICE_LOG_TAG"

SERVICE_LOG_SINK_STDIO = "stdio"
SERVICE_LOG_SINK_SYSTEMD_JOURNAL = "systemd_journal"
SERVICE_LOG_SINK_MACOS_UNIFIED = "macos_unified"

_LOG_FORMAT = "%(asctime)s %(levelname)s %(name)s %(message)s"
_TELEGRAM_BOT_URL_RE = re.compile(
    r"(?i)(https?://api\.telegram\.org/(?:file/)?bot)[^/\s\"']+"
)
_TELEGRAM_BOT_TOKEN_RE = re.compile(r"(?i)\bbot\d{5,}:[A-Za-z0-9_-]{20,}\b")
_BEARER_TOKEN_RE = re.compile(r"(?i)(\bbearer\s+)[A-Za-z0-9._~+\-/=]{8,}")
_SENSITIVE_QUERY_RE = re.compile(
    r"(?i)([?&](?:access_token|api_key|apikey|key|secret|password|authorization)=)[^&\s\"']+"
)


@dataclass(frozen=True)
class ServiceLogPlan:
    kind: str
    tag: str
    prompt_debug_path: Path
    journal_command: str = ""
    stream_command: str = ""

    def environment(self) -> dict[str, str]:
        if self.kind == "systemd_journal":
            sink = SERVICE_LOG_SINK_SYSTEMD_JOURNAL
        elif self.kind == SERVICE_LOG_SINK_MACOS_UNIFIED:
            sink = SERVICE_LOG_SINK_MACOS_UNIFIED
        else:
            sink = SERVICE_LOG_SINK_STDIO
        return {
            PAL_SERVICE_LOG_SINK_ENV: sink,
            PAL_SERVICE_LOG_TAG_ENV: self.tag,
        }

    def summary_entries(self) -> list[tuple[str, str]]:
        entries: list[tuple[str, str]] = []
        if self.journal_command:
            entries.append(("Journal", self.journal_command))
        elif self.stream_command:
            entries.append(("Unified log", self.stream_command))
        else:
            entries.append(("Service log", "stdout/stderr"))
        entries.append(("Prompt debug log", str(self.prompt_debug_path)))
        return entries


def service_log_plan(
    runtime_root: Path | str | None,
    *,
    service_name: str = "pal",
    platform_name: str | None = None,
) -> ServiceLogPlan:
    system = str(platform_name or platform.system() or "").lower()
    tag = _safe_log_tag(service_name)
    if system == "linux":
        unit = str(service_name or "pal").strip() or "pal"
        return ServiceLogPlan(
            kind="systemd_journal",
            tag=tag,
            prompt_debug_path=pal_log_path(runtime_root),
            journal_command=f"journalctl --user -u {unit} -f",
        )
    if system == "darwin":
        return ServiceLogPlan(
            kind=SERVICE_LOG_SINK_MACOS_UNIFIED,
            tag=tag,
            prompt_debug_path=pal_log_path(runtime_root),
            stream_command=f"log stream --style compact --predicate 'eventMessage CONTAINS \"[{tag}]\"'",
        )
    return ServiceLogPlan(
        kind=SERVICE_LOG_SINK_STDIO,
        tag=tag,
        prompt_debug_path=pal_log_path(runtime_root),
    )


def service_log_environment(
    runtime_root: Path | str | None,
    *,
    service_name: str = "pal",
    platform_name: str | None = None,
) -> dict[str, str]:
    return service_log_plan(runtime_root, service_name=service_name, platform_name=platform_name).environment()


def current_service_log_sink_description() -> str:
    sink = str(os.environ.get(PAL_SERVICE_LOG_SINK_ENV) or "").strip() or _default_sink_for_platform()
    tag = str(os.environ.get(PAL_SERVICE_LOG_TAG_ENV) or "pal").strip() or "pal"
    if sink == SERVICE_LOG_SINK_MACOS_UNIFIED:
        return f"macos_unified:{tag}"
    if sink == SERVICE_LOG_SINK_SYSTEMD_JOURNAL:
        return "systemd_journal"
    if sink == SERVICE_LOG_SINK_STDIO:
        return "stdio"
    return sink


class _ServiceLogModule(Protocol):
    SERVICE_LOG_REDACTION_ENABLED: int
    def redact_service_log(self, text: str) -> tuple[int, str | None]: ...


class NativeServiceLogRedactor:
    """An explicitly bound native policy; refusal never publishes raw input."""

    def __init__(self, module: object) -> None:
        native = cast(_ServiceLogModule, module)
        factory = bind_native_factory(lambda: ((native.SERVICE_LOG_REDACTION_ENABLED,), native.redact_service_log),
                                      (1,), "native service log redaction contract unavailable")
        self._redact = factory

    def __call__(self, value: object) -> str:
        try:
            code, result = self._redact(str(value or ""))
        except Exception:
            # A Python logging handler's error path can print the original
            # LogRecord. Publish only a static refusal even on conversion failure.
            return "[service log redaction refused: boundary]"
        if type(code) is int and code == 0 and isinstance(result, str):
            return result
        if type(code) is int and code in (1, 2, 3) and result is None:
            return f"[service log redaction refused: code={code}]"
        return "[service log redaction refused: invalid receipt]"


def configure_process_logging(*, component: str = "pal", level: int = logging.INFO,
                              redactor: Callable[[object], str] | None = None) -> None:
    policy = redact_service_log_text if redactor is None else redactor
    sink = str(os.environ.get(PAL_SERVICE_LOG_SINK_ENV) or "").strip() or _default_sink_for_platform()
    tag = _safe_log_tag(os.environ.get(PAL_SERVICE_LOG_TAG_ENV) or component)
    if sink == SERVICE_LOG_SINK_MACOS_UNIFIED and platform.system().lower() == "darwin":
        _configure_macos_unified_logging(tag=tag, level=level, redactor=policy)
        return
    logging.basicConfig(level=level, format=_LOG_FORMAT, stream=sys.stderr, force=True)
    _install_redacting_formatters(policy)


def _configure_macos_unified_logging(*, tag: str, level: int, redactor: Callable[[object], str]) -> None:
    try:
        import syslog
    except Exception:
        logging.basicConfig(level=level, format=_LOG_FORMAT, stream=sys.stderr, force=True)
        _install_redacting_formatters(redactor)
        return
    stdout = _SyslogTextStream(syslog_module=syslog, tag=tag, priority=syslog.LOG_INFO, redactor=redactor)
    stderr = _SyslogTextStream(syslog_module=syslog, tag=tag, priority=syslog.LOG_ERR, redactor=redactor)
    sys.stdout = stdout
    sys.stderr = stderr
    logging.basicConfig(level=level, format=_LOG_FORMAT, stream=stderr, force=True)
    _install_redacting_formatters(redactor)


class _RedactingFormatter(logging.Formatter):
    def __init__(self, fmt: str, *, redactor: Callable[[object], str] | None = None) -> None:
        super().__init__(fmt)
        self._redactor = redact_service_log_text if redactor is None else redactor

    def format(self, record: logging.LogRecord) -> str:
        try:
            return self._redactor(super().format(record))
        except Exception:
            # Handler.handleError would print the original record and args.
            return "[service log formatting refused]"


def _install_redacting_formatters(redactor: Callable[[object], str]) -> None:
    formatter = _RedactingFormatter(_LOG_FORMAT, redactor=redactor)
    for handler in logging.getLogger().handlers:
        handler.setFormatter(formatter)


def redact_service_log_text(value: object) -> str:
    text = str(value or "")
    text = _TELEGRAM_BOT_URL_RE.sub(r"\1<redacted>", text)
    text = _TELEGRAM_BOT_TOKEN_RE.sub("bot<redacted>", text)
    text = _BEARER_TOKEN_RE.sub(r"\1<redacted>", text)
    return _SENSITIVE_QUERY_RE.sub(r"\1<redacted>", text)


class _SyslogTextStream(io.TextIOBase):
    def __init__(self, *, syslog_module: Any, tag: str, priority: int, redactor: Callable[[object], str]) -> None:
        self._syslog = syslog_module
        self._tag = _safe_log_tag(tag)
        self._priority = priority
        self._redactor = redactor
        self._buffer = ""
        try:
            self._syslog.openlog(self._tag)
        except Exception:
            pass

    @property
    def encoding(self) -> str:
        return "utf-8"

    def writable(self) -> bool:
        return True

    def isatty(self) -> bool:
        return False

    def write(self, text: str) -> int:
        value = str(text or "")
        self._buffer += value
        while "\n" in self._buffer:
            line, self._buffer = self._buffer.split("\n", 1)
            self._emit(line)
        return len(value)

    def flush(self) -> None:
        if not self._buffer:
            return
        line = self._buffer
        self._buffer = ""
        self._emit(line)

    def _emit(self, line: str) -> None:
        text = self._redactor(line.strip())
        if not text:
            return
        try:
            self._syslog.syslog(self._priority, f"[{self._tag}] {text}")
        except Exception:
            pass


def _default_sink_for_platform() -> str:
    return SERVICE_LOG_SINK_STDIO


def _safe_log_tag(value: object) -> str:
    text = str(value or "pal").strip() or "pal"
    safe = []
    for char in text:
        if char.isalnum() or char in {"-", "_", "."}:
            safe.append(char)
        else:
            safe.append("_")
    return "".join(safe).strip("._")[:80] or "pal"
