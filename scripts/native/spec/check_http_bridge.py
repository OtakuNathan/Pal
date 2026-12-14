"""Check generated HTTP bridge transitions and composed credit/ownership guards."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "transport"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    tool = jacquard / "tools/tla.py"
    expected = json.loads((SPEC.parents[1] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")

    def run(*command):
        subprocess.run([str(arg) for arg in command], check=True)

    def emit(source, definition, image):
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{source}",
            f'-DSM_DEF="{definition}"', jacquard / "tools/emit_tla.cpp", "-o", image)

    def check(module, label, support=(), invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / label, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        for item in support:
            command += ["--support-module", item]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    def replace_one(source, before, after):
        if source.count(before) != 1:
            raise ValueError(f"expected exactly one mutant target: {before}")
        return source.replace(before, after)

    specs = [
        ("exchange", "HttpBridgeExchange", "Settled", [
            ("submit_fakes_terminal", "ON(Staged, Submit, Active)", "ON(Staged, Submit, Settled)", "ExchangeCoherence"),
            ("settle_keeps_active", "ON(Active, Settle, Settled)", "ON(Active, Settle, Active)", "ExchangeCoherence"),
        ]),
        ("pull", "HttpBridgePull", None, [
            ("borrow_loses_caller", "ON(Waiting, Borrow, Pulling)", "ON(Waiting, Borrow, Draining)", "CreditCoherence"),
            ("publish_loses_terminal", "ON(Pulling, Publish, Ready)", "ON(Pulling, Publish, Waiting)", "CreditCoherence"),
            ("discard_loses_waiter", "ON(Ready, Discard, Waiting)", "ON(Ready, Discard, Empty)", "CreditCoherence"),
            ("late_wait_loses_lower", "ON(Draining, Wait, Pulling)", "ON(Draining, Wait, Ready)", "CreditCoherence"),
        ]),
        ("cancel", "HttpBridgeCancel", "Sent", [
            ("request_stays_none", "ON(None, Request, Requested)", "ON(None, Request, None)", "CancelCoherence"),
        ]),
        ("pool", "HttpBridgePool", "Retired", [
            ("retire_stays_open", "ON(Open, Retire, Retired)", "ON(Open, Retire, Open)", "PoolCoherence"),
        ]),
    ]
    safety = SPEC / "HttpBridgeSafety.tla"
    support = [SPEC / f"{name}.tla" for _, name, _, _ in specs]
    with tempfile.TemporaryDirectory(prefix="pal-http-bridge-") as temp:
        work = Path(temp)
        for kind, name, terminal, mutants in specs:
            definition = f"http_bridge_{kind}.inc"
            emitter = work / name
            emit(DSL, definition, emitter)
            terminals = "{}" if terminal is None else "{" + json.dumps(terminal) + "}"
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
                "--check", "--terminals", terminals)
            module = SPEC / f"{name}.tla"
            check(module, f"{kind}_phase")
            for label, before, after, invariant in mutants:
                mutant = work / label
                mutant.mkdir()
                (mutant / definition).write_text(replace_one((DSL / definition).read_text(), before, after))
                image = mutant / "emitter"
                emit(mutant, definition, image)
                run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                    "--terminals", terminals)
                check(safety, label, [mutant / item.name if item == module else item for item in support], invariant)
        check(safety, "composed_safety", support)
        guards = [
            ("submit_after_cancel", '/\\ request /\\ waiter /\\ cancel = "None" /\\ ~stopping /\\ ~removed',
             '/\\ request /\\ waiter /\\ ~stopping /\\ ~removed', "NoSubmitAfterCancel"),
            ("borrow_without_reader_or_cancel", '/\\ (waiter \\/ cancel = "Sent") /\\ cancel # "Requested"',
             '/\\ cancel # "Requested"', "NoBorrowWithoutCredit"),
            ("discard_terminal", "/\\ IF result /\\ ~terminal", "/\\ IF result", "TerminalCoherence"),
            ("remove_occupied_pool", "/\\ ~removed /\\ retired /\\ terminal /\\ removed' = TRUE",
             "/\\ ~removed /\\ retired /\\ removed' = TRUE", "PoolCoherence"),
        ]
        for label, before, after, invariant in guards:
            mutant = work / label
            mutant.mkdir()
            (mutant / safety.name).write_text(replace_one(safety.read_text(), before, after))
            config = safety.with_suffix(".cfg")
            (mutant / config.name).write_text(config.read_text())
            check(mutant / safety.name, label, support, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
