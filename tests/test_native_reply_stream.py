"""Visible dialogue accumulator parity; not an execution or model stream."""
from __future__ import annotations

import random

from pal.memory.persistence.reply_stream import PortableReplyStream, native_reply_stream
from tests.test_native_live_bridge import native_module


def test_native_reply_stream_matches_portable_fold(native_module):
    native = native_reply_stream(native_module)
    portable = PortableReplyStream()
    rng = random.Random(312)
    for i in range(2000):
        turn = rng.choice(("one", "two", "中文", "one\0two"))
        text = rng.choice(("", "中文🌚", "x", "\0", "line\n"))
        value = (turn, text, f"timestamp-{i}")
        action = rng.randrange(8)
        if action < 5:
            native.append(value)
            portable.append(value)
        elif action < 7:
            assert native.take(value) == portable.take(value)
        else:
            native.clear()
            portable.clear()
        assert native.pending() == portable.pending()


def test_stream_instances_are_independent_and_large_delta_is_exact(native_module):
    first = native_reply_stream(native_module)
    second = native_reply_stream(native_module)
    fragment = "中文🌚\0"
    for _ in range(10000):
        first.append(("turn", fragment, "first"))
    assert second.pending() == ()
    assert first.take(("turn", "", "last")) == (fragment * 10000, "first")
    assert second.take(("turn", "terminal", "last")) == ("terminal", "last")
    assert first.pending() == second.pending() == ()


def test_native_stream_partial_reply_retains_legacy_archive_fields(native_module, tmp_path):
    from tests.test_resident_history import app, begin, frozen, history_records
    instance = app(tmp_path)
    instance.history._streams = native_reply_stream(native_module)
    memory = begin(instance)
    instance.history.record_stream("t", "text_delta", "可见")
    instance.history.record_stream("t", "text_delta", "文本")
    assert instance.history._streams.pending() == ("t",)
    assert memory.history.turns[0].metadata.get("conversation_replies") is None
    instance.history.finish_partial_stream("t")
    instance.history.finish_partial_stream("t")
    memory.settle_l1_turn("t")
    records = history_records(frozen(memory))
    assert records[-1]["text"] == "可见文本"
    assert records[-1]["partial"] is True
    assert records[-1]["origin"] == "channel_submission"
    assert records[-1]["timestamp"]
