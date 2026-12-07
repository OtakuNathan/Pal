from __future__ import annotations

import logging
from types import SimpleNamespace

import pytest

from pal.foundation.service_logging import (
    NativeServiceLogRedactor,
    _RedactingFormatter,
    _SyslogTextStream,
    redact_service_log_text,
)


def _native():
    return pytest.importorskip("_pal_native_resident")


@pytest.mark.parametrize("text", [
    "",
    "ordinary 中文 😀",
    "https://api.telegram.org/file/bot1234:fixture/file",
    'https://api.telegram.org/bot1234:fixture/send "?API_KEY=example&other=ok"',
    "bot123456789:abcdefghijklmnopqrstuvwxyzABCDEFG",
    "Authorization: Bearer fixture-bearer-token",
    "Bearer\u3000fixture-bearer-token",
    "prefix?access_token=example&password=another\nnext",
    "Bearer abc  Bot123456:abc",
    "https://API.TELEGRAM.ORG/bot123456:fixture/action",
    "bearer\tfixture-12345678",
    "x\x00?api_key=fixture",
    "ébot123456789:abcdefghijklmnopqrstuvwxyzABCDEFG",
    "İnput ?apİkey=example",
])
def test_native_service_log_matches_portable_policy(text):
    native = _native()
    assert native.redact_service_log(text) == (0, redact_service_log_text(text))


def test_native_binding_refusal_contains_no_input():
    with pytest.raises(RuntimeError, match="contract unavailable"):
        NativeServiceLogRedactor(SimpleNamespace())

    for reply in [(1, None), (2, None), (3, None), (0, None), (99, "fixture-secret")]:
        fake = SimpleNamespace(SERVICE_LOG_REDACTION_ENABLED=1, redact_service_log=lambda _: reply)
        assert NativeServiceLogRedactor(fake)("fixture-secret").startswith("[service log redaction refused:")
        assert "fixture-secret" not in NativeServiceLogRedactor(fake)("fixture-secret")

    def conversion_failure(_):
        raise ValueError("fixture-secret")

    broken = SimpleNamespace(SERVICE_LOG_REDACTION_ENABLED=1, redact_service_log=conversion_failure)
    assert NativeServiceLogRedactor(broken)("fixture-secret") == "[service log redaction refused: boundary]"


def test_actual_native_formatter_and_syslog_share_bound_policy(monkeypatch):
    policy = NativeServiceLogRedactor(_native())

    def forbidden(_):
        raise AssertionError("portable policy must not run")

    monkeypatch.setattr("pal.foundation.service_logging.redact_service_log_text", forbidden)
    formatter = _RedactingFormatter("%(message)s", redactor=policy)
    record = logging.LogRecord("test", logging.INFO, __file__, 1,
                               "Authorization: Bearer fixture-secret", (), None)
    assert formatter.format(record) == "Authorization: Bearer <redacted>"
    lines = []
    syslog = SimpleNamespace(openlog=lambda _: None, syslog=lambda priority, text: lines.append((priority, text)))
    stream = _SyslogTextStream(syslog_module=syslog, tag="fixture", priority=3, redactor=policy)
    stream.write("Authorization: Bearer fixture-")
    stream.write("secret\n")
    stream.flush()
    assert lines == [(3, "[fixture] Authorization: Bearer <redacted>")]


def test_native_invalid_unicode_refuses_without_raw_text():
    result = NativeServiceLogRedactor(_native())("fixture-secret\ud800")
    assert result.startswith("[service log redaction refused:")
    assert "fixture-secret" not in result


def test_invalid_format_does_not_send_raw_record_to_logging_error_handler():
    formatter = _RedactingFormatter("%(message)s")
    record = logging.LogRecord("test", logging.INFO, __file__, 1,
                               "fixture-secret %d", ("fixture-secret",), None)
    assert formatter.format(record) == "[service log formatting refused]"


def test_native_service_log_unicode_boundaries_and_rule_order():
    from itertools import product

    native = _native()
    boundary = ("", " ", "é", "\u0301", "_", "\u200c", "\u1c89", "\u3000")
    tokens = ("bot１２３４５:" + "A" * 25, "bot12345:" + "İ" * 24,
              "Bearer\u3000synthetic-token", "https://apİ.telegram.org/fıle/botfixture/file",
              "?api_key=fixture&secret=synthetic", "Bearer synthetic-token?api_key=fixture")
    for left, token, right in product(boundary, tokens, boundary):
        value = left + token + right
        assert native.redact_service_log(value) == (0, redact_service_log_text(value))
