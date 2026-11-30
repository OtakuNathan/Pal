"""Capacity is offered before a producer transfers its owned events."""
from pal.bunshin.source import BunshinEventSource
from pal.channel.runtime import ChannelRuntime
from pal.channel.source import ChannelEventSource
from pal.control.catalog import ControlCatalogSource
from pal.control.service import ControlPlane
from pal.core.events import BoundedEventSource
from pal.core.mailbox import Mailbox
from pal.foundation import EventEnvelope


def test_mailbox_bounded_drain_preserves_fifo_and_untransferred_tail():
    mailbox = Mailbox()
    for index in range(5):
        mailbox.put(index)
    assert mailbox.drain(limit=0) == []
    assert mailbox.drain(limit=2) == [0, 1]
    mailbox.put(5)
    assert mailbox.drain(limit=2) == [2, 3]
    assert mailbox.drain() == [4, 5]
    assert not mailbox.has_pending()


def test_channel_source_only_drains_native_capacity():
    runtime = ChannelRuntime()
    source = ChannelEventSource(runtime)
    assert isinstance(source, BoundedEventSource)
    events = [EventEnvelope(event_kind="test", source_kind="channel", payload=index) for index in range(5)]
    for event in events:
        runtime.mailbox.put(event)
    assert source.drain_bounded(None, limit=0) == []
    assert source.drain_bounded(None, limit=2) == events[:2]
    assert source.prepare(None)
    assert source.drain_bounded(None, limit=1) == events[2:3]
    assert source.drain(None) == events[3:]


def test_bunshin_bounded_source_negotiates_rpc_capacity_before_draining():
    class Provider:
        def __init__(self):
            self.pending = [{"event_kind": "terminal", "task_id": str(index)} for index in range(5)]
            self.limits = []
        def has_pending_events(self): return bool(self.pending)
        def drain_events_sync(self, *, limit):
            self.limits.append(limit)
            selected, self.pending = self.pending[:limit], self.pending[limit:]
            return {"events": selected}
    provider = Provider()
    source = BunshinEventSource(provider, drain_limit=3)
    assert isinstance(source, BoundedEventSource)
    assert source.drain_bounded(None, limit=0) == [] and not provider.limits
    assert [event.payload["task_id"] for event in source.drain_bounded(None, limit=2)] == ["0", "1"]
    assert provider.limits == [2]
    assert source.prepare(None)
    assert [event.payload["task_id"] for event in source.drain_bounded(None, limit=8)] == ["2", "3", "4"]
    assert provider.limits == [2, 3]
    assert not provider.pending


def test_control_catalog_zero_capacity_does_not_claim_revision():
    source = ControlCatalogSource(ControlPlane())
    assert source.prepare(None)
    assert source.drain_bounded(None, limit=0) == []
    assert source.prepare(None)
    assert len(source.drain_bounded(None, limit=1)) == 1
    assert not source.prepare(None)


def test_legacy_plugin_source_contract_is_still_recognized_as_unbounded():
    class LegacySource:
        source_id = "legacy"
        def prepare(self, context): return True
        def drain(self, context): return []
    assert not isinstance(LegacySource(), BoundedEventSource)
