"""Passive role source-reference ledger parity and refusal cases."""
from threading import Thread

import pytest

from pal.memory.contracts import L2Entry
from pal.memory.role_recall_ledger import NativeRoleRecallLedger, PortableRoleRecallLedger
from tests.test_native_live_bridge import native_module  # noqa: F401


def entry(identity, ref, *, kind="fact", scope="project", source="l3_recall"):
    return L2Entry(identity, kind, scope, "title", "summary", source_kind=source, source_ref=ref)


def test_batch_projection_matches_legacy(native_module):
    portable = PortableRoleRecallLedger()
    native = NativeRoleRecallLedger(native_module)
    entries = [
        entry("first", "fact:a"), entry("second", "fact:a"),
        entry("first", "case:b"),
        entry("behavior", "fact:c", scope="\u3000behavior "),
        entry("rule", "fact:d", kind=" behavior_rule "),
        entry("advice", "fact:e", source=" behavior_advice "),
        entry("other", "other:f"),
    ]
    for ledger in (portable, native):
        ledger.record(entries)
        assert ledger.snapshot() == {"first": "case:b", "second": "fact:a"}
        assert len(ledger) == 2
        assert ledger.sources(["fact:a"]) == ("case:b",)
        ledger["third"] = "case:b"
        ledger.remove_refs(["case:b"])
        assert ledger.snapshot() == {"second": "fact:a"}
        del ledger["second"]
        with pytest.raises(KeyError):
            del ledger["missing"]
        ledger.record(entries)
        ledger.clear()
        assert not ledger


def test_native_restore_and_record_are_atomic(native_module):
    ledger = NativeRoleRecallLedger(native_module)
    ledger.record([entry("old", "case:old")])
    with pytest.raises(ValueError, match="role recall references"):
        ledger.record([entry("new", "fact:a"), entry("", "fact:b")])
    assert ledger.snapshot() == {"old": "case:old"}
    for value in ({1: "fact:a"}, {"": "fact:a"}, {"bad": ["fact:a"]}, {"bad": "other:a"}):
        with pytest.raises(ValueError, match="role recall references"):
            ledger.with_snapshot(value)
    candidate = ledger.with_snapshot({"new": "fact:a"})
    assert isinstance(candidate, NativeRoleRecallLedger)
    assert candidate.snapshot() == {"new": "fact:a"}
    assert ledger.snapshot() == {"old": "case:old"}

    raw = native_module.RoleRecallLedger(1)
    assert raw.restore('{"old":"case:old"}') == 0
    for invalid in ('{"new":"fact:a","new":"case:b"}', '{"new":null}',
                    '{"new":"other:a"}', '{"bad\\u0000":"fact:a"}'):
        assert raw.restore(invalid) == 2
        assert dict(raw.read()[1]) == {"old": "case:old"}


def test_native_ledger_refuses_wrong_thread(native_module):
    raw = native_module.RoleRecallLedger(1)
    assert raw.assign("old", "fact:a") == 0
    receipts = []

    def other_thread():
        receipts.extend([raw.count()[0], raw.read()[0], raw.assign("other", "fact:b")])

    worker = Thread(target=other_thread)
    worker.start()
    worker.join()
    assert receipts == [1, 1, 1]
    assert dict(raw.read()[1]) == {"old": "fact:a"}
