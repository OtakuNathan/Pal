"""Native fixed endpoint records and ordinary storage handoff."""
from concurrent.futures import ThreadPoolExecutor
from dataclasses import asdict
import sqlite3

import pytest

from pal.channel.models import ChannelEndpointModel
from pal.channel.native_data import EndpointRecord, NativeChannelDataFactory
from pal.channel.repository import ChannelEndpointRepository
from pal.foundation.persistence import PalV2Database
from tests.test_native_live_bridge import native_module  # noqa: F401


def make_database(root):
    db = PalV2Database(root / "pal.sqlite3")
    db.initialize((ChannelEndpointModel,))
    return db


def normalize(row):
    if row is None:
        return None
    if isinstance(row, EndpointRecord):
        return asdict(row)
    return {name: getattr(row, name) for name in EndpointRecord.__dataclass_fields__}


def test_native_channel_data_matches_portable(native_module, tmp_path, monkeypatch):
    factory = NativeChannelDataFactory(native_module)
    monkeypatch.setattr("pal.channel.native_data.utc_now", lambda: "fixture-time")
    monkeypatch.setattr("pal.channel.repository.utc_now", lambda: "fixture-time")
    outcomes = []
    for native in (False, True):
        db = make_database(tmp_path / str(native))
        repo = factory(db.db_path) if native else ChannelEndpointRepository()
        try:
            first = repo.upsert(endpoint_id="fixture-茶", channel_kind="unmounted", binding_key="local-record",
                                max_message_chars=123, preferred_parse_mode="plain",
                                binding_metadata={"wide": 2**140 + 7, "nested": {"old": True}})
            facts = [normalize(first)]
            facts.append(normalize(repo.upsert(endpoint_id=first.endpoint_id, enabled=False,
                         max_message_chars=None, preferred_parse_mode=None, supports_message_edit=True)))
            facts.append(normalize(repo.find_by_binding(channel_kind=first.channel_kind, binding_key=first.binding_key)))
            facts.append(normalize(repo.merge_binding_metadata(first.endpoint_id, {"nested": {"new": False}, "extra": "茶"})))
            facts.append(normalize(repo.set_attached(first.endpoint_id, False)))
            facts.append(normalize(repo.set_attached(first.endpoint_id, True)))
            assert not repo.list_enabled()
            facts.append(normalize(repo.set_enabled(first.endpoint_id, True)))
            facts.append([normalize(row) for row in repo.list_enabled(channel_kind="unmounted")])
            facts.append(normalize(repo.set_enabled("missing", True)))
            facts.append(normalize(repo.merge_binding_metadata("missing", {"data": 1})))
            facts.append(normalize(repo.upsert(endpoint_id="other", channel_kind="other", binding_key="private-record",
                                             enabled=False, send_policy_blob={"opaque": 2**120})))
            facts.append([normalize(row) for row in repo.list_all()])
            outcomes.append(facts)
        finally:
            if native:
                repo.close()
            db.close()
    assert outcomes[0] == outcomes[1]


def test_native_channel_data_transactions_and_portable_handoff(native_module, tmp_path):
    db = make_database(tmp_path)
    repo = NativeChannelDataFactory(native_module)(db.db_path)
    try:
        created = repo.upsert(endpoint_id="fixture", channel_kind="unmounted", binding_key="local-record",
                              binding_metadata={"wide": 2**150})
        with pytest.raises(RuntimeError, match="extent=2"):
            repo.upsert(endpoint_id="duplicate", channel_kind=created.channel_kind, binding_key=created.binding_key)
        assert len(repo.list_all()) == 1
        with ThreadPoolExecutor(max_workers=2) as pool:
            one = pool.submit(repo.merge_binding_metadata, "fixture", {"first": "a"})
            two = pool.submit(repo.merge_binding_metadata, "fixture", {"second": "b"})
            assert one.result(timeout=10) is not None
            assert two.result(timeout=10) is not None
        current = repo.get("fixture")
        assert current.binding_metadata == {"wide": 2**150, "first": "a", "second": "b"}
        with sqlite3.connect(db.db_path) as sql:
            sql.execute("CREATE TRIGGER invalid_channel_row AFTER UPDATE ON channel_endpoints "
                        "BEGIN UPDATE channel_endpoints SET binding_metadata='[]' WHERE endpoint_id=NEW.endpoint_id; END")
        with pytest.raises(RuntimeError, match="extent=2"):
            repo.set_attached("fixture", False)
        with sqlite3.connect(db.db_path) as sql:
            sql.execute("DROP TRIGGER invalid_channel_row")
        assert repo.get("fixture") == current
        assert normalize(ChannelEndpointRepository().get("fixture")) == asdict(current)
        ChannelEndpointRepository().merge_binding_metadata("fixture", {"portable": True})
        assert repo.get("fixture").binding_metadata["portable"] is True
    finally:
        repo.close()
        db.close()
    with pytest.raises(RuntimeError, match="closed"):
        repo.list_all()
    absent = tmp_path / "absent.sqlite3"
    with pytest.raises(RuntimeError):
        NativeChannelDataFactory(native_module)(absent)
    assert not absent.exists()


def test_native_channel_data_cold_constructor(native_module, tmp_path, monkeypatch):
    factory = NativeChannelDataFactory(native_module)
    monkeypatch.setattr(native_module, "CHANNEL_DATA_ENABLED", 0)
    monkeypatch.setattr(native_module, "ChannelData", None)
    with pytest.raises(RuntimeError, match="contract unavailable"):
        NativeChannelDataFactory(native_module)
    db = make_database(tmp_path)
    try:
        repo = factory(db.db_path)
        assert repo.list_all() == []
        repo.close()
    finally:
        db.close()


@pytest.mark.parametrize("existing", [False, True])
def test_native_startup_transfers_one_actual_endpoint_owner(native_module, tmp_path, monkeypatch, existing):
    import asyncio
    from tests.legacy_host.native_profile import _PILOTS
    from tests.legacy_host.runtime_app import open_runtime
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)
    root = tmp_path / "runtime"
    if existing:
        provisioned = WizardService().provision_stub_runtime(root)
        with sqlite3.connect(provisioned.registration.runtime.db_path) as sql:
            sql.execute("UPDATE channel_endpoints SET endpoint_id='retained-recovery' WHERE endpoint_id='socket_default'")
        provisioned.database.close()

    actual = NativeChannelDataFactory.__call__
    owners = []

    def capture(factory, database):
        result = actual(factory, database)
        owners.append(result)
        return result

    def forbidden(*args, **kwargs):
        pytest.fail("native startup entered the portable channel row owner")

    monkeypatch.setattr(NativeChannelDataFactory, "__call__", capture)
    for method in ("__init__", "get", "list_all", "find_by_binding", "upsert", "set_enabled", "set_attached", "merge_binding_metadata"):
        monkeypatch.setattr(ChannelEndpointRepository, method, forbidden)

    async def run():
        handle = open_runtime(root, native_core=True)
        try:
            assert len(owners) == 1
            assert handle.channel_provider_manager.repository is owners[0]
            assert handle.core.context.require_port("channel:provider_manager").repository is owners[0]
            rows = owners[0].list_all(channel_kind="socket")
            assert len(rows) == 1
            assert rows[0].endpoint_id == ("retained-recovery" if existing else "socket_default")
        finally:
            await handle.stop_async()
        assert owners[0].closed

    asyncio.run(run())
