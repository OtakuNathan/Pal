"""Independent private endpoints used by the installed attachment tests."""
import os
from pathlib import Path
from pal.plugins.sidecar import Plugin, Result

name = Path(__file__).parent.name
if name == "plugin":  # bwrap uses the same private path for both programs.
    name = Path(__file__).with_name("identity").read_text()
class Service(Plugin):
    async def close(self):
        if self.name == "supplier":
            with (Path(os.environ["PAL_PLUGIN_STATE"]) / "closed").open("a") as output:
                print(os.getpid(), file=output)


app = Service(name)
old = None


async def echo(caller, data):
    assert caller == "consumer"
    assert data == bytes(range(256)) * 8401
    return data[::-1]


if name == "supplier":
    app.peers.services["echo.v1"] = echo
else:
    app.peers.required.add("echo.v1")

    @app.tool(is_parallel_safe=False, alias="probe", canonical="consumer.probe", description="Exercise direct RPC",
              use_when="Testing grants", do_not_use_when="Handling private data",
              input_schema={"type": "object", "additionalProperties": False})
    async def probe(args):
        global old
        if old is not None:
            try:
                await old.call(b"wrong")
            except (ConnectionError, OSError):
                pass
            else:
                raise RuntimeError("Old grant still open")
        try:
            channel = app.peers.client("echo.v1")
        except LookupError:
            return Result("no-grant", "none")
        data = bytes(range(256)) * 8401
        received = await channel.call(data)
        assert received == data[::-1]
        old = channel
        return Result(f"received={len(received)},link={channel.link},pid={os.getpid()}", "none")


app.run()
