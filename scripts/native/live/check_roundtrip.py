"""Verify both legacy-root and mapped-root recovery in a new private runtime."""
import argparse
import contextlib
from pathlib import Path
import json
import shutil
import subprocess
import sys
import tempfile
import time

from benchmark_runtime import loopback_sse, provision, resident_command
from pal.memory.persistence.journal import ResidentJournalStore
from pal.socket_client import default_socket_path


def run(*, first_native: bool = False) -> None:
    with loopback_sse("stub") as url:
        compare(Path(tempfile.mkdtemp(prefix="p.roundtrip.")), url, first_native)


def compare(root: Path, url: str, first_native: bool) -> None:
    workspace = root
    root = workspace / "runtime"
    provision(root, url)
    migrate = Path(__file__).resolve().parents[3] / "scripts/migrate_resident_journal.py"
    expected = []
    sequence = ("native", "python", "native") if first_native else ("python", "native", "python")
    for index, backend in enumerate(sequence, 1):
        message = f"private restart {index} {backend}"
        expected.append([message, "stub response"])
        if index > 1:
            # The secrets store is bound to the private root path. Transfer
            # only the journal offline and retain the previous mapped files.
            if backend == "native":
                subprocess.run([sys.executable, str(migrate), "import-v1", str(root)], check=True, stdout=subprocess.PIPE)
            else:
                export = workspace / f"export-{index}"
                subprocess.run([sys.executable, str(migrate), "export-v1", str(root), str(export)],
                               check=True, stdout=subprocess.PIPE)
                (root / "data/core").rename(workspace / f"mapped-{index}")
                (export / "data/core").rename(root / "data/core")
            with contextlib.closing(ResidentJournalStore(root, read_only=True)) as transferred:
                if transferred.read() != point:
                    raise AssertionError(f"private {backend} handoff changed the checkpoint")
        if backend == "native" and (root / "memory").exists():
            # Legacy re-installs its own 0.1.0 manifest on every launch.
            # Stage the new built-in declaration before opening committed L3.
            manifest = Path("plugins_builtin/sqlite_vec_l3/plugin.toml")
            target = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(Path(__file__).resolve().parents[3] / "python/pal" / manifest, target)
        logfile = root / f"process-{index}.log"
        with logfile.open("w") as output:
            child = subprocess.Popen(resident_command(root, backend),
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
                if child.returncode != 0 and sys.exc_info()[0] is None:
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
