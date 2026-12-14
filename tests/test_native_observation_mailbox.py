import asyncio
import json
from types import SimpleNamespace
from unittest.mock import Mock

from pal.channel.native_turn_observer import TurnObserver
from pal.shared.native_observations import post_core_observation, subscribe_core_events


def test_observation_resync_and_generation_fence(tmp_path):
    def post(topic, event, **extra):
        assert post_core_observation(str(tmp_path), json.dumps(dict(topic=topic, event=event, **extra))) == 1

    async def run():
        initial = dict(sleeping=False, turns=[], failures=[], safe_modes=[])
        post("runtime.snapshot", initial)
        seen = []
        sub = subscribe_core_events(tmp_path, lambda *args: seen.append(args), ["custom.test"], max_pending=2)
        post("custom.test", {"count": 1})
        active = dict(initial, turns=[{"turn_id": "one"}])
        post("turn.start", active["turns"][0], state=active)
        post("custom.test", {"count": 2})
        await asyncio.sleep(0)
        assert seen == [("runtime.snapshot", active), ("custom.test", {"count": 2})]
        assert sub.dropped == 2
        seen[0][1]["turns"].clear()
        post("custom.test", {"count": 3})
        sub.close()
        sub.close()
        late = []
        replacement = subscribe_core_events(tmp_path, lambda *args: late.append(args))
        await asyncio.sleep(0)
        assert len(seen) == 2
        assert late == [("runtime.snapshot", active)]
        replacement.close()

    asyncio.run(run())


def test_turn_observer_reload_and_route_change(tmp_path):
    async def run():
        endpoint = Mock(endpoint=SimpleNamespace(endpoint_id="tg"))
        turn = dict(turn_id="t", endpoint_id="tg", reply_target={"chat_id": 1})
        state = dict(sleeping=False, turns=[turn], failures=[], safe_modes=[])
        post_core_observation(str(tmp_path), json.dumps(dict(topic="runtime.snapshot", event=state)))
        old = TurnObserver(tmp_path, endpoint)
        await asyncio.sleep(0)
        old.close()
        new = TurnObserver(tmp_path, endpoint)
        turn["reply_target"] = {"chat_id": 2}
        post_core_observation(str(tmp_path), json.dumps(dict(topic="turn.start", event=turn, state=state)))
        await asyncio.sleep(0)
        new.close()
        assert [(handle.reply_target["chat_id"], kind) for (handle, kind, _), _ in endpoint.send_status.call_args_list] == [
            (1, "typing_start"), (1, "working_stop"), (1, "typing_start"), (1, "working_stop"),
            (2, "typing_start"), (2, "working_stop"),
        ]

    asyncio.run(run())


def test_turn_typing_tracks_only_origin_and_stops_once(tmp_path):
    async def run():
        origin = Mock(endpoint=SimpleNamespace(endpoint_id="tg"))
        peer = Mock(endpoint=SimpleNamespace(endpoint_id="other"))
        observers = [TurnObserver(tmp_path, endpoint) for endpoint in (origin, peer)]
        turn = dict(turn_id="t", endpoint_id="tg", reply_target={"chat_id": 42})
        try:
            for topic in ("turn.start", "turn.start", "turn.end", "turn.end"):
                state = dict(sleeping=False, turns=[turn] if topic == "turn.start" else [], failures=[], safe_modes=[])
                event = turn if topic == "turn.start" else {"turn_id": "t"}
                frame = json.dumps(dict(topic=topic, event=event, state=state))
                assert post_core_observation(str(tmp_path), frame) == 1
            await asyncio.sleep(0)
        finally:
            for observer in observers:
                observer.close()
        peer.send_status.assert_not_called()
        assert [(handle.reply_target, kind, data["typing_owner"])
                for (handle, kind, data), _ in origin.send_status.call_args_list] == [
            ({"chat_id": 42}, "typing_start", "turn:t"),
            ({"chat_id": 42}, "working_stop", "turn:t"),
        ]

    asyncio.run(run())


def test_custom_topic_overflow_before_first_snapshot(tmp_path):
    async def run():
        seen = []
        sub = subscribe_core_events(tmp_path, lambda *args: seen.append(args), max_pending=2)
        try:
            for index in range(3):
                frame = json.dumps(dict(topic="plugin.progress", event={"index": index}))
                assert post_core_observation(str(tmp_path), frame) == 1
            await asyncio.sleep(0)
            assert sub.dropped == 2
            assert seen == [("plugin.progress", {"index": 2})]
        finally:
            sub.close()

    asyncio.run(run())


def test_snapshot_state_failure_cannot_strand_typing(tmp_path, caplog):
    async def run():
        endpoint = Mock(endpoint=SimpleNamespace(endpoint_id="tg"))
        endpoint.on_runtime_state.side_effect = RuntimeError("state rendering failed")
        turn = dict(turn_id="t", endpoint_id="tg", reply_target={"chat_id": 42})

        def snapshot(turns):
            frame = dict(topic="runtime.snapshot", event=dict(turns=turns, failures=[], safe_modes=[], sleeping=False))
            assert post_core_observation(str(tmp_path), json.dumps(frame)) == 1

        snapshot([turn])
        observer = TurnObserver(tmp_path, endpoint)
        try:
            await asyncio.sleep(0)
            snapshot([])
            await asyncio.sleep(0)
            assert [call.args[1] for call in endpoint.send_status.call_args_list] == ["typing_start", "working_stop"]
            assert endpoint.on_runtime_state.call_count == 2
            assert "state rendering failed" in caplog.text
        finally:
            observer.close()

    asyncio.run(run())
