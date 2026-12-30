"""Pin the small header distribution or verify a self-contained checkout offline."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
dest = root / "src/include/softusb"
lock = dest / "source.json"
files = ("control.def", "device.hpp", "plugin_service_phase.inc", "protocol.hpp", "transfer.hpp")
parser = argparse.ArgumentParser(description=__doc__)
group = parser.add_mutually_exclusive_group(required=True)
group.add_argument("--from-repo", type=Path)
group.add_argument("--check", action="store_true")
args = parser.parse_args()
if args.from_repo:
    def git(*cmd):
        return subprocess.check_output(["git", "-C", args.from_repo, *cmd])
    rev = git("rev-parse", "--verify", "HEAD").decode().strip()
    images = {name: git("show", f"{rev}:include/softusb/{name}") for name in files}
    images["LICENSE"] = git("show", f"{rev}:LICENSE")
    dest.mkdir(exist_ok=True)
    for name, data in images.items():
        (dest / name).write_bytes(data)
    lock.write_text(json.dumps({"project": "softusb", "commit": rev, "sha256": {
        name: hashlib.sha256(data).hexdigest() for name, data in images.items()
    }}, indent=2) + "\n")
manifest = json.loads(lock.read_text())
if set(manifest["sha256"]) != {*files, "LICENSE"}:
    raise SystemExit("Incomplete SoftUSB distribution")
for name, sha in manifest["sha256"].items():
    if hashlib.sha256((dest / name).read_bytes()).hexdigest() != sha:
        raise SystemExit(f"SoftUSB drift in {name}")
print("SoftUSB", manifest["commit"])
