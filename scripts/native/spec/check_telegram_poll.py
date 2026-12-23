"""Compare the provider Jacquard graph and verify polling ownership with TLC."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
SPEC = ROOT / "src/spec"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("jacquard", "jar", "output"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jar, jac, out = (p.resolve() for p in (args.jar, args.jacquard, args.output))
    pin = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != pin:
        parser.error("Unexpected TLC jar")
    out.mkdir(parents=True, exist_ok=True)
    tool = [sys.executable, jac / "tools/tla.py"]
    for graph in ("telegram_poll", "telegram_host", "telegram_stream", "telegram_journal"):
        emitter = out / graph
        subprocess.run([args.cxx, "-std=c++14", "-I", jac / "include", "-I", ROOT / "providers/telegram/native",
                        f'-DSM_DEF="{graph}.inc"', jac / "tools/emit_tla.cpp", "-o", emitter], check=True)
        subprocess.run([*tool, "generate", "--emitter", emitter, "--output", SPEC,
                        "--terminals", '{"Closed"}', "--check"], check=True)
    for name in ("TelegramHost", "TelegramPoll", "TelegramStream", "TelegramJournal", "TelegramStreamSafety", "TelegramPollSafety"):
        support = ["--support-module", SPEC / (name.removesuffix("Safety") + ".tla")] if name.endswith("Safety") else []
        subprocess.run([*tool, "check", "--module", SPEC / (name + ".tla"), "--jar", jar,
                        "--output", out / name, "--workers", "1", "--heap", "128m",
                        "--timeout", "60", *support], check=True)


if __name__ == "__main__":
    main()
