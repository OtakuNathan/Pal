"""Differential evidence for the exception-disabled passive archive projector."""
from __future__ import annotations

import itertools
import json
import os
from pathlib import Path
import random
import subprocess

import pytest

from pal.memory.persistence.conversation import redact_conversation_text


@pytest.fixture
def driver() -> Path:
    configured = os.environ.get("PAL_NATIVE_ARCHIVE_REDACTION_DRIVER")
    live = os.environ.get("PAL_NATIVE_LIVE_DIR")
    path = Path(configured) if configured else Path(live or ".") / "native_archive_redaction_driver"
    if not path.is_file():
        pytest.skip("native archive redaction driver is not built")
    return path.resolve()


def project(driver: Path, inputs: list[str]) -> list[dict]:
    process = subprocess.run(
        [driver], input="".join(json.dumps(text, ensure_ascii=False) + "\n" for text in inputs),
        text=True, capture_output=True, check=True, timeout=30,
    )
    # Python splitlines also treats Unicode whitespace as line separators.
    lines = process.stdout.split("\n")
    assert lines[-1] == ""
    assert len(lines) == len(inputs) + 1
    return [json.loads(line) for line in lines[:-1]]


def test_native_archive_redaction_portable_oracle(driver):
    spaces = [" ", "\t", "\n", "\r", "\v", "\f", "\x1c", "\x85", "\xa0", "\u2028", "\u3000", ""]
    fields = ["password", "passwd", "access_token", "refresh-token", "authtoken", "token",
              "api_key", "APIKEY", "apİkey", "apıkey", "ſecret", "secret", "unknown"]
    values = ["demo-only", '"sample value"', "'fixture '", "[redacted]", "abc,after",
              "é中\xa0after", 'a\\"b', ""]
    cases = [f"{key}{space}={space}{value}" for key, space, value in itertools.product(fields, spaces, values)]
    cases.extend(
        f"prefix\n{header}{space}:{space}{value}\nnext"
        for header, space, value in itertools.product(
            ["Cookie", "sEt-CoOkİe", "Authorization", "proxy-authorızatıon", "bearer"], spaces, values)
    )
    # Include Unicode 15/16 additions: the selected Python and installed
    # PCRE2 can have different alphanumeric property databases.
    boundaries = [" ", "é", "\u0301", "\u200c", "_", "", "\u1c89", "\U00011f02", "\U0001e4d0"]
    synthetic_tokens = ["sk-" + "A" * 24, "ghp_" + "B" * 24, "AKIA" + "A" * 16,
                        "bot１２３４５:" + "A" * 25, "bot12345:" + "İ" * 24,
                        "bot" + "\U00011f50" * 5 + ":" + "B" * 25]
    cases.extend(
        f"prefix{before}{token}{after}suffix"
        for before, token, after in itertools.product(boundaries, synthetic_tokens, boundaries)
    )
    cases.extend([
        "", "普通对话不是凭据", "https://api.telegram.org/bot" + "X" * 32 + "/send",
        "https://apİ.telegram.org/fıle/bot" + "X" * 32 + "/file",
        "https://a:b@fixture.invalid/path?authorization=mock&secret=mock",
        "http://fixture.invalid/?key=demo&unknown=preserved",
        "-----BEGIN RSA PRIVATE KEY-----\nFAKE KEY\n-----END RSA PRIVATE KEY-----",
        '"a\\npassword=abc\\nnext"', '"foo\\u0062earer x\\nnext"',
        '"bad\\escape" token=mock', '"\\udhello" token=fixture', '"é\\uD83D\\uDE00 token=demo"', "\x00token=foo",
        "a" * 100_000 + "\nAuthorization: Bearer demo-only\nordinary evidence",
        ("token=fixture; " * 1000) + "end",
        '"' + "\\n" * 100_000 + 'token=fixture"',
        'password="' + "\\n" * 100_000 + 'fixture"',
    ])
    # Escaped strings exercise recursive diagnostic masking *before* the
    # higher-level archive rules. The cases are synthetic, not runtime logs.
    cases.extend(json.dumps(text, ensure_ascii=False) for text in random.Random(5).sample(cases, 500))
    cases.extend(json.dumps(text, ensure_ascii=False) for text in cases[-500:])
    results = project(driver, cases)
    for text, result in zip(cases, results, strict=True):
        assert result == {"text": redact_conversation_text(text)}


def test_unrepresentable_nested_text_refuses_without_a_partial_result(driver):
    # The outer string is valid UTF-8. The embedded JSON string decodes to
    # an isolated UTF-16 surrogate; a partial result must never be published.
    assert project(driver, ['"\\ud800 password=fixture"']) == [{"error": 1}]
    assert project(driver, ["ordinary text after refusal"]) == [{"text": "ordinary text after refusal"}]
