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
