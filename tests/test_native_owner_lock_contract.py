"""Native owner mailbox: no shared-state lock and no lost admission receipt."""
from __future__ import annotations

from pathlib import Path
import re
import select
import time

import pytest

from tests.test_native_live_bridge import native_module  # noqa: F401


def test_production_native_business_sources_have_no_mutex_or_cv():
    root = Path(__file__).resolve().parents[1] / "experiments/native_core"
    roots = ("kernel", "transport", "live", "execution", "history", "model",
             "persistence", "prompt", "ir", "include", "detail")
    forbidden = re.compile(
        r"\bstd::(?:mutex|recursive_mutex|shared_mutex|condition_variable(?:_any)?|lock_guard|unique_lock|shared_lock)\b"
    )
    violations = []
    for directory in roots:
        for path in (root / directory).rglob("*"):
            if path.suffix not in {".cpp", ".hpp", ".h", ".cc", ".cxx"}:
                continue
            for number, line in enumerate(path.read_text().splitlines(), 1):
                if forbidden.search(line):
                    violations.append(f"{path.relative_to(root)}:{number}: {line.strip()}")
    assert not violations, "\n".join(violations)


def test_ff_owner_mailbox_delivers_exact_admission_receipts_in_bursts(native_module):
    if not getattr(native_module, "USER_ASYNC_ADMISSION_ENABLED", False):
        pytest.skip("async user admission ABI unavailable")
    session = native_module.LiveSession(1, 8, False, False)
    assert session.barrier("hold", True) == "queued"
    admitted = False
    serial = 0

    def drain_until(predicate):
        deadline = time.monotonic() + 5
        notices = []
        while not predicate(notices):
            remaining = deadline - time.monotonic()
            assert remaining > 0, notices
            assert select.select([session.wake_fd()], [], [], remaining)[0]
            notices.extend(session.drain_values())
        return notices

    try:
        for _ in range(64):
            submitted = set()
            for _ in range(8):
                serial += 1
                ref = str(serial)
                result = session.post_user_reference_async("held", ref)
                assert result in {"queued", "full"}
                if result == "queued":
                    submitted.add(ref)
            assert submitted
            notices = drain_until(
                lambda batch: sum(n["type"] == "user_admission" for n in batch) == len(submitted)
            )
            receipts = [n for n in notices if n["type"] == "user_admission"]
            assert {n["reference"] for n in receipts} == submitted
            for notice in receipts:
                assert notice["status"] == ("duplicate" if admitted else "queued")
                admitted = True
    finally:
        session.request_stop()
        drain_until(lambda batch: any(n["type"] == "stopped" for n in batch))
        import json
        assert json.loads(session.join_json())["clean"]
