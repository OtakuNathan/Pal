"""Portal entry point for one physical provider generation."""
from pal.channel.sidecar import run

if __name__ == "__main__":
    run("websocket_bridge", __file__)
