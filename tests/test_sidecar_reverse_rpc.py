"""Exercise both serial spaces over an actual encoded Portal connection."""
import asyncio

import pytest


def test_reverse_event_ack_and_framing():
    rpc = pytest.importorskip("_pal_sidecar")
    from pal.plugins.peers import Peers

    class Writer:
        def __init__(self):
            self.parts = []

        def is_closing(self):
            return False

        def write(self, frame):
            method, identity, ticket, part = rpc.unpack(frame)
            assert (method, identity, ticket) == (rpc.PostEvent, 31, len(self.parts) + 1)
            self.parts.append(part)
            for wrong in ((rpc.Peer, 31, ticket), (method, 32, ticket), (method, 31, ticket + 1)):
                with pytest.raises(ValueError):
                    peers.event_receipt(rpc.respond(*wrong, True, b""))
            receipt = rpc.respond(method, identity, ticket, ticket != 3, b"")
            peers.event_receipt(receipt)
            with pytest.raises(ValueError):
                peers.event_receipt(receipt)

        async def drain(self):
            await asyncio.sleep(0)

    peers = Peers("test")
    writer = Writer()

    async def exercise():
        peers.bind(31, writer)
        assert await peers.post_event(b"x" * 524289)
        assert writer.parts == [b"\x00" + b"x" * 524288, b"\x01x"]
        assert not await peers.post_event(b"refused")
        assert peers.idle()

    asyncio.run(exercise())


@pytest.mark.parametrize("disposition", [2, 3, None])
def test_withdraw_stops_event_admission_and_returns_the_last_claim(disposition):
    import socket
    from pal.plugins.event_sidecar import EventPort

    async def exercise(reader):
        posted = asyncio.Event()
        response = asyncio.get_running_loop().create_future()
        settlements = []

        class Device:
            descriptor = reader.fileno()
            poll = receipt = None

            def take(self):
                assert not posted.is_set()
                return ("claim", "event")

            async def post_event(self, payload):
                posted.set()
                return await response

            def settle(self, token, result):
                settlements.append((token, result))
                return 1

        device = Device()
        port = EventPort(device)
        port.connect(device)
        port._notify()
        await posted.wait()
        if disposition is None:
            withdrawal = asyncio.create_task(port.withdraw({}))
            await asyncio.sleep(0)
            assert not withdrawal.done()
            response.set_result(False)
            await withdrawal
        else:
            response.set_result(True)
            for invalid in (dict(claim="other", disposition=2), dict(claim="claim", disposition=1)):
                with pytest.raises(ValueError):
                    await port.withdraw(invalid)
            await port.withdraw(dict(claim="claim", disposition=disposition))
        port._notify()
        assert port.idle() and settlements == [("claim", disposition or 2)]
        port.close()

    reader, writer = socket.socketpair()
    with reader, writer:
        asyncio.run(exercise(reader))
