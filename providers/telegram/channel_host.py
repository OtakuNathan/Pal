"""Portal entry point for one physical provider generation."""
from pal.channel.sidecar import run

if __name__ == "__main__":
    run("telegram", __file__, consumes=("artifact.ingest.v1",))
