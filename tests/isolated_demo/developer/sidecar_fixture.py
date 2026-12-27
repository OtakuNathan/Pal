import asyncio
import os
import sys
from pal.plugins.sidecar import Delivery, Plugin, Result

service = Plugin("fixture")
release = asyncio.Event()
actions = []


async def commit():
    actions.append("commit")


async def abort():
    actions.append("abort")


async def ack():
    actions.append("ack")


@service.tool(is_parallel_safe=False, alias="echo", canonical="fixture.echo", description="Echo text",
              use_when="Testing a connection", do_not_use_when="Working on actual data",
              input_schema={"type": "object", "properties": {"value": {"type": "string"}},
                            "required": ["value"], "additionalProperties": False})
async def echo(args):
    if args["value"] == "pid":
        return Result("child=" + str(os.getpid()), "none")
    if args["value"] == "delivery":
        return Result("delivery requested", "none", Delivery(commit, abort, ack))
    if args["value"] == "malformed":
        return Result("private invalid metadata", "none", Delivery(commit, abort, ack), detail={"broken": True})
    if args["value"] == "verify_abort":
        return Result(",".join(actions), "none")
    if args["value"] == "crash":
        os._exit(12)
    if args["value"] == "wait":
        await asyncio.Event().wait()
    if args["value"] == "first":
        await release.wait()
        return Result("first", "none", Delivery(commit, abort, ack))
    if args["value"] == "second":
        release.set()
    if args["value"] == "verify":
        assert actions == ["commit", "ack"]
    return Result(args["value"], "none")


if "sandbox" in sys.argv:
    import os
    from pathlib import Path
    import socket
    assert os.environ["HOME"] == "/tmp"
    assert not Path("/home").exists()
    assert not Path("/run/docker.sock").exists()
    assert all(name == "lo" for _, name in socket.if_nameindex())
    assert os.statvfs("/pal/pal").f_flag & os.ST_RDONLY

service.run()
