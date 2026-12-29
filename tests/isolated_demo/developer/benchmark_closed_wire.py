"""Isolated warm-filesystem, cold-process comparison. Run as a module."""
import argparse
from dataclasses import replace
import json
from pathlib import Path
from statistics import median
from tempfile import TemporaryDirectory

from pal.llm.serde import message_from_payload
from .test_native_lr_projection import (
    MessageRole, WireShape, entry, exchange, satellite_fixture, satellite_probe, satellite_source, text, tool_request,
)


def compare_shapes(build, source, repeats):
    left = tuple(message_from_payload(msg) for block in source for msg in block["segment"])
    right = replace(tool_request(), messages=(text(MessageRole.USER, "summarize", "r"),))
    for shape in (WireShape.GEMINI_INTERACTIONS, WireShape.ANTHROPIC_MESSAGES, WireShape.OPENAI_COMPLETION):
        driver = f"native_closed_wire_{shape.value}_driver"
        _, (shell, full) = exchange(build, shape, [entry("full", right),
                                                  entry("full", replace(right, messages=left + right.messages))])
        times = []
        for n in range(repeats):
            with TemporaryDirectory() as root:
                data = {"blocks": source, "measure": True}
                saved = satellite_probe(build, root, "receipt-write", data, driver=driver)
                loaded = satellite_probe(build, root, "sat-load", {}, driver=driver)
                if n == 0:
                    reply = satellite_probe(build, root, "read", json.loads(shell), driver=driver)
                    assert reply["request"].encode() == full
                times.append(dict(loaded, bytes=sum(saved["sizes"]), write_ns=saved["write_ns"],
                                  encode_ns=saved["encode_ns"], derive_ns=saved["derive_ns"]))
        print(shape.value, json.dumps({k: median(r[k] for r in times) for k in times[0]}))


def compare(build, root, repeats, all_shapes):
    for label, tools, text in (("short", 1, "hello"), ("tools", 64, "hello"),
                               ("long", 1, " the" * 100000), ("escaped", 1, '甲\n"\\' * 50000)):
        timings = []
        blocks, right, full = satellite_fixture(build, tools, text, timings=timings)
        print(label, "reuse and full generation CPU ns", [median(column) for column in zip(*timings)])
        stats = {"ir": [], "sat": [], "checked": [], "receipt": []}
        source = satellite_source(blocks)
        oracle = None
        for n in range(repeats):
            for mode in (stats if n % 2 == 0 else reversed(stats)):
                with TemporaryDirectory(dir=root) as temp:
                    folder = Path(temp)
                    data = {"blocks": blocks if mode == "sat" else source, "measure": True}
                    saved = satellite_probe(build, folder, mode + "-write", data)
                    loaded = satellite_probe(build, folder, "ir-load" if mode == "ir" else "sat-load", {})
                    stats[mode].append(dict(loaded, bytes=sum(saved["sizes"]), write_ns=saved["write_ns"],
                                            encode_ns=saved["encode_ns"], derive_ns=saved["derive_ns"]))
                    if n == 0 and mode != "ir":
                        reply = satellite_probe(build, folder, "read", right)
                        assert reply["request"].encode() == full
                        if oracle is None:
                            oracle = reply["index"]
                            owned = sum(len(row.get("text", "").encode())
                                        for b in oracle for row in b["satellite"]["archive"])
                            print(label, "owned text bytes", owned)
                        assert oracle == reply["index"]
                    if n == 0 and root:
                        sample = root / label / mode
                        sample.parent.mkdir(exist_ok=True)
                        folder.rename(sample)
        for mode, runs in stats.items():
            print(label, mode, json.dumps({k: median(r[k] for r in runs) for k in runs[0]}))
        if all_shapes:
            compare_shapes(build, source, repeats)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--samples", type=Path, help="create a fresh directory for synthetic profiling journals")
    parser.add_argument("--repeats", type=int, default=11)
    parser.add_argument("--all-shapes", action="store_true")
    args = parser.parse_args()
    if args.samples:
        args.samples.mkdir(mode=0o700)
    compare(args.build.resolve(), args.samples, args.repeats, args.all_shapes)
