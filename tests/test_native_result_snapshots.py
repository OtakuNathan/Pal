"""Native snapshot authority differential and physical-effect refusal tests."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from dataclasses import replace
import errno
from pathlib import Path
from random import Random

import pytest

from pal.execution.native_result_snapshots import (
    NativeSnapshotError, SnapshotCode, SnapshotOp, native_snapshot_factory,
)
from pal.execution.result_snapshots import ResultSnapshotStore
from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def stores(native_module, tmp_path):
    if not getattr(native_module, "EXECUTION_SNAPSHOT_ENABLED", False):
        pytest.skip("snapshot-enabled native extension not built")
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    try:
        yield ResultSnapshotStore(tmp_path / "python"), native_snapshot_factory(native_module, gate)(tmp_path / "native")
    finally:
        gate.close()


def test_differential_native_snapshot_lifetime(stores):
    portable, native = stores
    rng = Random(10235)
    pairs = {}
    owners = {f"owner{i}": set() for i in range(8)}
    pending = set()
    for step in range(420):
        action = rng.randrange(7)
        available = set(pairs)
        if action <= 1 or not available:
            key = str(step)
            pairs[key] = tuple(store.capture(f"中文-{step}", call_id=key, lifetime="round") for store in stores)
            pending.add(key)
        elif action == 2:
            name = rng.choice(list(owners))
            ids = rng.sample(sorted(available), min(len(available), rng.randrange(4)))
            for i, store in enumerate(stores):
                store.own(name, (pairs[key][i] for key in ids))
            owners[name] = set(ids)
        elif action == 3:
            name = rng.choice(list(owners))
            for store in stores:
                store.release(name)
            owners[name].clear()
        elif action == 4:
            key = rng.choice(sorted(available))
            for store in stores:
                store.finish_delivery(lifetime="round", call_id=key)
            pending.discard(key)
        elif action == 5:
            for store in stores:
                store.discard_pending()
            pending.clear()
        else:
            for store in stores:
                store.reap()
        # Own replaces an owner without an implicit reap, so compare actual
        # inventory and bytes (not a guessed eager-retirement policy).
        observed = []
        for i, store in enumerate(stores):
            values = store.references()
            observed.append(tuple((r.origin_call_id, r.digest, r.size_bytes, Path(r.path).read_bytes()) for r in values))
        assert observed[0] == observed[1], step
        remaining = {entry[0] for entry in observed[0]}
        pairs = {key: value for key, value in pairs.items() if key in remaining}


def test_failed_unlink_retries_and_stale_ticket_cannot_remove_new_claim(stores, monkeypatch):
    _, store = stores
    ref = store.capture("copy", call_id="c", lifetime="s")
    unlink = Path.unlink
    def fail(path, *args, **kwargs):
        if str(path) == ref.path:
            raise OSError(errno.EACCES, "denied")
        return unlink(path, *args, **kwargs)
    monkeypatch.setattr(Path, "unlink", fail)
    store.finish_delivery(lifetime="s", call_id="c")
    assert store.lookup_path(ref.path) == ref
    assert Path(ref.path).is_file()
    monkeypatch.setattr(Path, "unlink", unlink)
    claims = store._call(SnapshotOp.CLAIM_REAP, variant=5)
    (ticket, _), = claims
    with pytest.raises(NativeSnapshotError) as exc:
        store.own("reader", (ref,))
    assert exc.value.code == SnapshotCode.RETIRING
    store._write(SnapshotOp.SETTLE, (ticket, ref.snapshot_id, False))
    (next_ticket, _), = store._call(SnapshotOp.CLAIM_REAP, variant=5)
    assert next_ticket != ticket
    with pytest.raises(NativeSnapshotError) as exc:
        store._write(SnapshotOp.SETTLE, (ticket, ref.snapshot_id, True))
    assert exc.value.code == SnapshotCode.STALE
    store._write(SnapshotOp.SETTLE, (next_ticket, ref.snapshot_id, False))
    store.reap()
    assert not Path(ref.path).exists()
    with pytest.raises(NativeSnapshotError) as exc:
        store.own("reader", (ref,))
    assert exc.value.code == SnapshotCode.STALE


def test_parallel_readers_and_owners_share_no_python_authority(stores):
    _, store = stores
    ref = store.capture("stable", call_id="c", lifetime="s")
    with ThreadPoolExecutor(max_workers=12) as pool:
        owners = tuple(pool.map(lambda _: store.new_owner(), range(96)))
        list(pool.map(lambda owner: store.own(owner, (ref,)), owners))
        store.finish_delivery(lifetime="s", call_id="c")
        assert all(pool.map(lambda _: store.lookup_path(ref.path) == ref, range(96)))
        list(pool.map(store.release, owners[:-1]))
        assert Path(ref.path).exists()
        store.release(owners[-1])
    assert not Path(ref.path).exists()
    assert not store.references()


def test_ref_identity_conflict_is_atomic_and_history_transfer_conservative(stores):
    _, store = stores
    ref = store.capture("keep", call_id="c", lifetime="s")
    different = replace(ref, digest="other")
    with pytest.raises(NativeSnapshotError) as exc:
        store.own("reader", (different,))
    assert exc.value.code == SnapshotCode.CONFLICT
    assert store.references() == (ref,)
    unknown = replace(ref, snapshot_id="a"*32, path=str(store.root / ("a"*32+".txt")))
    with pytest.raises(NativeSnapshotError):
        store._write(SnapshotOp.TRANSFER, ((((1, "history", "turn"), ((unknown.snapshot_id, unknown.path, unknown.digest, unknown.size_bytes, unknown.origin_call_id, unknown.coverage),)),), ()))
    assert store._call(SnapshotOp.IS_CONSERVATIVE)
    store.finish_delivery(lifetime="s", call_id="c")
    assert Path(ref.path).exists()
