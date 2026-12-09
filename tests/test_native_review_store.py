"""Exact native review storage receipts and durable portable handoff."""
from __future__ import annotations

import random

import pytest

from pal.memory.native_review_store import NativeReviewStoreFactory
from pal.memory.review_store import PortableReviewStore, ReviewRecord
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def factory(native_module):
    if getattr(native_module, "MEMORY_REVIEW_STORE_ENABLED", 0) != 2:
        pytest.skip("native review storage requires the full history image")
    return NativeReviewStoreFactory(native_module)


def test_native_review_store_exact_transactions_and_closed_receipts(factory):
    store = factory(None)
    owner = store._owner
    assert owner.status() == (0, 0, 0, 0)
    try:
        with store.operation() as operation:
            ticket = operation._ticket
            with operation.transaction() as txn:
                pending = owner.apply((6, ticket, 1))[1]
                assert pending > 0
                assert owner.apply((6, ticket, 2))[1] == 0
                assert owner.apply((6, ticket + 1, 1))[0][0] == 3
                assert owner.apply((1, pending + 1, "a"))[0][0] == 3
                assert owner.apply((5, pending + 1, True))[0][0] == 3
                assert owner.apply((9, ticket + 1))[0][0] == 3
                assert owner.apply((9, ticket))[0][0] == 2
                with pytest.raises(RuntimeError, match="code=2"):
                    with store.transaction():
                        pytest.fail("busy operation admitted")
                with pytest.raises(RuntimeError, match="active operation"):
                    store.close()
                assert txn.read("a") is None
                row = ReviewRecord("a", "hash", '{"text":"中文"}', "1")
                txn.insert(row)
                assert txn.read("a") == row
                assert txn.list() == (row,)
            assert owner.apply((6, ticket, 1))[1] == 0
            assert owner.apply((0, ticket, 1))[0][0] == 3
            with pytest.raises(RuntimeError, match="transaction is closed"):
                txn.read("a")
            # The operation remains exclusive across the provider/transaction gap.
            with pytest.raises(RuntimeError, match="code=2"):
                with store.operation():
                    pytest.fail("overlapping operation admitted")
            with operation.transaction() as next_txn:
                assert owner.apply((6, ticket, 2))[1] > pending
                assert next_txn.read("a") == row
                with pytest.raises(RuntimeError, match="code=4"):
                    next_txn.save("missing", "{}", "2")
        with pytest.raises(RuntimeError, match="operation is closed"):
            with operation.transaction():
                pytest.fail("released operation admitted")
    finally:
        store.close()
    with pytest.raises(RuntimeError, match="store is closed"):
        with store.transaction():
            pytest.fail("closed store admitted")


@pytest.mark.parametrize("seed", range(4))
def test_native_review_store_matches_portable_transaction_sequence(factory, seed):
    rng = random.Random(seed)
    portable = PortableReviewStore(None)
    native = factory(None)

    class Rollback(Exception):
        pass

    try:
        for index in range(200):
            try:
                with portable.transaction() as left, native.transaction() as right:
                    assert left.list() == right.list()
                    for offset in range(rng.randrange(1, 5)):
                        name = f"batch-{rng.randrange(13)}"
                        time = f"{index:05d}-{offset}"
                        state = '{"value":' + str(rng.randrange(100)) + '}'
                        existing = left.read(name)
                        assert right.read(name) == existing
                        if existing is None:
                            row = ReviewRecord(name, f"hash-{name}", state, time)
                            left.insert(row)
                            right.insert(row)
                        else:
                            left.save(name, state, time)
                            right.save(name, state, time)
                        assert left.read(name) == right.read(name)
                        assert left.list() == right.list()
                    if rng.randrange(3) == 0:
                        raise Rollback()
            except Rollback:
                pass
            with portable.transaction() as left, native.transaction() as right:
                assert left.list() == right.list()
    finally:
        native.close()
        portable.close()


def test_native_review_store_durable_handoff_and_read_only(factory, tmp_path):
    storage = MemoryStorage(tmp_path / "中文")
    storage.create_initial()
    portable = PortableReviewStore(storage)
    row = ReviewRecord("batch", "hash", '{"title":"原始"}', "one")
    with portable.transaction() as txn:
        txn.insert(row)
    portable.close()
    native = factory(storage)
    try:
        with native.transaction() as txn:
            assert txn.read("batch") == row
            txn.save("batch", '{"title":"更新"}', "two")
        with pytest.raises(OSError, match="abort"):
            with native.transaction() as txn:
                txn.save("batch", '{"title":"未提交"}', "three")
                raise OSError("abort")
    finally:
        native.close()
    reopened = PortableReviewStore(storage)
    try:
        with reopened.transaction() as txn:
            assert txn.read("batch") == ReviewRecord("batch", "hash", '{"title":"更新"}', "two")
    finally:
        reopened.close()
    with pytest.raises(PermissionError, match="catalog is read-only"):
        factory(MemoryStorage(tmp_path / "中文", read_only=True))


def test_native_review_store_lost_receipts_reconcile_only_local_transaction(factory):
    store = factory(None)
    owner = store._owner

    class LostBegin:
        def apply(self, command):
            receipt = owner.apply(command)
            if command[0] == 0:
                raise OSError("lost begin")
            return receipt

    class LostCommit:
        def apply(self, command):
            receipt = owner.apply(command)
            if command[0] == 5 and command[2]:
                raise OSError("lost commit")
            return receipt

    try:
        store._owner = LostBegin()
        with pytest.raises(OSError, match="lost begin"):
            with store.transaction():
                pytest.fail("no transaction should be published")
        store._owner = LostCommit()
        with pytest.raises(OSError, match="lost commit"):
            with store.transaction() as txn:
                txn.insert(ReviewRecord("once", "hash", "{}", "one"))
        store._owner = owner
        with store.transaction() as txn:
            assert txn.list() == (ReviewRecord("once", "hash", "{}", "one"),)
    finally:
        store._owner = owner
        store.close()


def test_native_review_transactions_serialize_with_independent_portable_catalog(factory, tmp_path):
    from concurrent.futures import ThreadPoolExecutor
    from threading import Event

    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    native = factory(storage)
    portable = PortableReviewStore(storage)
    started = Event()
    acquired = Event()
    row = ReviewRecord("visible-after-commit", "hash", "{}", "one")

    def independent_read():
        started.set()
        with portable.transaction() as txn:
            acquired.set()
            return txn.read(row.batch_id)

    try:
        with ThreadPoolExecutor(max_workers=1) as pool:
            with native.transaction() as txn:
                txn.insert(row)
                read = pool.submit(independent_read)
                assert started.wait(3)
                # Its independent BEGIN IMMEDIATE cannot see or write the
                # uncommitted row, but it will proceed once Native settles.
                assert not acquired.wait(0.05)
            assert read.result(timeout=3) == row
    finally:
        native.close()
        portable.close()


def test_native_review_operation_lost_receipts_never_release_another_owner(factory):
    store = factory(None)
    owner = store._owner
    class LostEnter:
        request = ""
        def apply(self, command):
            receipt = owner.apply(command)
            if command[0] == 7:
                self.request = command[1]
                raise OSError("lost operation enter")
            return receipt
    class LostLeave:
        request = ""
        def apply(self, command):
            receipt = owner.apply(command)
            if command[0] == 7:
                self.request = command[1]
            if command[0] == 9:
                raise OSError("lost operation leave")
            return receipt
    try:
        enter = LostEnter()
        store._owner = enter
        with pytest.raises(OSError, match="lost operation enter"):
            with store.operation():
                pytest.fail("unacknowledged operation entered")
        assert owner.apply((8, enter.request))[1] == 0
        leave = LostLeave()
        store._owner = leave
        with pytest.raises(OSError, match="lost operation leave"):
            with store.transaction() as txn:
                txn.insert(ReviewRecord("once", "hash", "{}", "one"))
        assert owner.apply((8, leave.request))[1] == 0
        store._owner = owner
        with store.operation() as active:
            assert owner.apply((8, enter.request))[1] == 0
            assert owner.apply((8, leave.request))[1] == 0
            assert owner.apply((9, active._ticket - 1))[0][0] == 3
            with active.transaction() as txn:
                assert txn.list() == (ReviewRecord("once", "hash", "{}", "one"),)
    finally:
        store._owner = owner
        store.close()


def test_scoped_native_review_facet_is_collectible(factory):
    import gc
    import sys
    import weakref
    from pal.control.contracts import ControlRoute

    store = factory(None)
    route = ControlRoute("local", "socket", {"chat_id": "test"})
    candidate = {"kind": "fact", "title": "Preference", "summary": "Use explicit types",
                 "source_excerpt": "Use explicit types", "topics": ["engineering"]}

    class Facet:
        def __init__(self):
            self.actions = []

        def __call__(self, request):
            action, provider, batch, source, rows, refs = request
            self.actions.append(action)
            assert provider == "fixture"
            if action == 0:
                return 1, "", "", "", "", ""
            assert action == 2
            return 0, "", '["doc"]', '{"status":"ok","results":[]}', "ok", ""

    try:
        for index in range(32):
            facet = Facet()
            pin = weakref.ref(facet)
            count = sys.getrefcount(facet)
            state, _ = store.coordinate(0, f"proposal-{index}", facet, provider="fixture",
                                        source={}, route=route, candidates=[candidate])
            batch = state["batch_id"]
            state, _ = store.coordinate(2, batch, facet, route=route,
                                        args={"decision": "accept", "revision": state["revision"], "candidate_id": "c1"})
            state, _ = store.coordinate(2, batch, facet, route=route,
                                        args={"decision": "submit", "revision": state["revision"]})
            state, status = store.coordinate(3, batch, facet)
            assert status == "ok" and state["status"] == "completed"
            assert facet.actions == [0, 2]
            assert sys.getrefcount(facet) == count
            del facet
            gc.collect()
            assert pin() is None
    finally:
        store.close()
