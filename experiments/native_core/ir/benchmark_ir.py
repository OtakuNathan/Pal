"""Independent canonical IR materialization/hold measurement, not whole Pal."""
from __future__ import annotations

import argparse
import gc
import json
from pathlib import Path
import subprocess
import sys
import time


def pss() -> int | None:
    path = Path("/proc/self/smaps_rollup")
    if not path.exists():
        return None
    for line in path.read_text().splitlines():
        if line.startswith("Pss:"):
            return int(line.split()[1])
    return None


def python_child() -> None:
    from pal.llm.serde import message_from_payload
    from pal.llm.ir import TextPartIR
    baseline = pss()
    data = sys.stdin.read()
    start, cpu = time.perf_counter(), time.process_time()
    batch = tuple(message_from_payload(item) for item in json.loads(data))
    del data
    gc.collect()
    parts = sum(len(m.parts) for m in batch)
    text_bytes = sum(len(p.text.encode()) for m in batch for p in m.parts if isinstance(p, TextPartIR))
    elapsed = time.perf_counter()-start
    measured = pss()
    print(json.dumps({"mode":"python", "messages":len(batch), "parts":parts, "text_bytes":text_bytes,
        "baseline_pss_kib":baseline, "held_pss_kib":measured, "cpu_seconds":time.process_time()-cpu, "wall_seconds":elapsed}))


def parent(driver: Path, count: int, repeats: int) -> None:
    values = []
    for i in range(count):
        values.append({"role":"user" if i%2==0 else "assistant", "parts":[{"kind":"text", "text":f"message {i}: " + "你好 abcd "*64}],
            "message_id":f"msg-{i}", "state":"complete", "semantic_kind":"", "prompt_region":"settled_history", "replay":None,
            "metadata":{"index":i, "labels":["offline","history"], "detail":{"a":True,"b":None}}})
    raw=json.dumps(values,ensure_ascii=False,separators=(",",":"))
    rows=[]
    for _ in range(repeats):
        for command in ([sys.executable,__file__,"--child"],[str(driver.resolve()),"measure"]):
            result=subprocess.run(command,input=raw,text=True,capture_output=True,check=True,timeout=120)
            rows.append(json.loads(result.stdout.strip().splitlines()[-1]))
    assert all(row["messages"]==count and row["parts"]==rows[0]["parts"] and row["text_bytes"]==rows[0]["text_bytes"] for row in rows)
    print(json.dumps({"same_message_part_and_text_byte_counts":True,"serialized_bytes":len(raw.encode()),"runs":rows},indent=2))


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--child", action="store_true")
    parser.add_argument("--driver", type=Path)
    parser.add_argument("--messages", type=int, default=12000)
    parser.add_argument("--repeats", type=int, default=3)
    args=parser.parse_args()
    if args.child: python_child()
    else: parent(args.driver,args.messages,args.repeats)
