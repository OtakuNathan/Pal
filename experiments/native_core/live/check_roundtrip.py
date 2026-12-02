"""Verify both legacy-root and mapped-root recovery in a new private runtime."""
import argparse
from pathlib import Path
import json
import subprocess
import sys
import tempfile
import time

from benchmark_runtime import provision
from pal.core.native_backend import select_native_core
from pal.memory.persistence.journal import ResidentJournalStore
from pal.socket_client import default_socket_path


def run(*, first_native: bool = False) -> None:
    if not select_native_core(None):
        raise RuntimeError("Run this check with the installed native wheel")
    root = Path(tempfile.mkdtemp(prefix="p.roundtrip."))
    provision(root)
    expected = []
    sequence = ("native", "python", "native") if first_native else ("python", "native", "python")
    for index, backend in enumerate(sequence, 1):
        message = f"private restart {index} {backend}"
        expected.append([message, "stub response"])
        flags = [] if backend == "native" else ["--python-core"]
        logfile = root / f"process-{index}.log"
        with logfile.open("w") as output:
            child = subprocess.Popen([sys.executable, "-m", "pal.main", "run", *flags, "--runtime-root", str(root)],
                                     stdout=output, stderr=subprocess.STDOUT)
            try:
                deadline = time.monotonic() + 90
                while not default_socket_path(root).is_socket():
                    if child.poll() is not None or time.monotonic() >= deadline:
                        raise RuntimeError(f"private {backend} startup failed: {logfile}")
                    time.sleep(0.05)
                client = subprocess.run([sys.executable, "-m", "pal.main", "client", "--runtime-root", str(root),
                                         "--message", message], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                        text=True, timeout=60, check=True)
                if backend == "native" and "stub response" not in client.stdout:
                    raise AssertionError(f"native socket client did not show its answer: {client.stdout!r}")
                # The client observes local reply acceptance, not joined close.
                time.sleep(1)
            finally:
                if child.poll() is None:
                    child.terminate()
                    try:
                        child.wait(60)
                    except subprocess.TimeoutExpired:
                        child.kill()
                        child.wait()
                if child.returncode != 0:
                    raise RuntimeError(f"private {backend} shutdown failed: {logfile}")
        store = ResidentJournalStore(root, read_only=True)
        try:
            point = store.read()
        finally:
            store.close()
        if point is None:
            raise AssertionError("private runtime has no restore point")
        turns = point["modules"]["memory"]["payload"]["l1_turns"]
        actual = [[part["text"] for item in turn["messages"] for part in item["parts"] if part["kind"] == "text"]
                  for turn in turns]
        if actual != expected or any(turn["state"] != "settled" for turn in turns):
            raise AssertionError(f"{backend} recovery lost history: {actual!r}")
    print(json.dumps({"root": str(root), "sequence": sequence, "settled_turns": len(expected),
                      "mapped": (root / "data/core/resident_state.v2.head").is_file()}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--first-native", action="store_true")
    run(first_native=parser.parse_args().first_native)
