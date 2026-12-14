"""Independent legacy/native L1 restore benchmark, using only inert synthetic text.

The selected source tree and native image are explicit. No bootstrap,
channels, tools, network access or real checkpoint is involved. Compare
common persisted facts after measuring the owner, not Python debug views.
The optional wire workload includes envelope conversion and original reference
inspection, starting from the same synthetic MessagePack value in both
processes. It does not measure journal authentication or disk I/O.
"""
from __future__ import annotations

import argparse
import gc
import hashlib
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import time


def memory_kib() -> dict[str, int]:
    keys = {"Rss", "Pss"}
    return {
        key: int(value.split()[0])
        for line in Path("/proc/self/smaps_rollup").read_text().splitlines()
        if ":" in line
        for key, value in [line.split(":", 1)]
        if key in keys
    }


def canonical_digest(value: object) -> str:
    digest = hashlib.sha256()
    encoder = json.JSONEncoder(ensure_ascii=False, sort_keys=True, separators=(",", ":"))
    for part in encoder.iterencode(value):
        digest.update(part.encode("utf-8"))
    return digest.hexdigest()


def worker(mode: str, source: Path, image: Path, turns: int, messages: int,
           text_bytes: int, wire_mode: bool) -> dict:
    import pal.memory.runtime_state as runtime_state
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.llm.serde import message_to_payload
    from pal.memory.service import MemoryService

    assert Path(runtime_state.__file__).resolve().is_relative_to(source / ("src" if mode == "legacy" else "python"))
    provenance = {"source": str(source)}
    if mode == "native":
        import _pal_native_resident as native
        from pal.memory.history_owner import native_history_owner_factory
        from pal.memory.metadata_state import NativeMemoryMetadataState
        from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata
        from pal.memory.native_turn_storage import native_turn_table_factory
        from pal.memory.service import InMemoryL1Store
        from pal.memory.turn_ir import L1TurnStore

        assert Path(native.__file__).resolve().is_relative_to(image)
        assert native.HISTORY_COLD_RECORD_ENABLED == 4
        assert native.PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED == 5
        provenance["image"] = str(Path(native.__file__).resolve())
        service = MemoryService(
            l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native))),
            l2_store=None,
            metadata_state=NativeMemoryMetadataState(native),
            history_owner_factory=native_history_owner_factory(native),
        )
        port = runtime_state.MemoryRuntimeStatePort(
            service, native_checkpoint_metadata=NativeMemoryCheckpointMetadata(
                native, retire_legacy_projection=True))
    else:
        assert "_pal_native_resident" not in sys.modules
        service = MemoryService()
        port = runtime_state.MemoryRuntimeStatePort(service)

    if wire_mode:
        import msgpack
        from types import SimpleNamespace
        from pal.core.runtime_state import runtime_spec_hash
        registry = SimpleNamespace(modules={"memory": SimpleNamespace(runtime_state_port=port)})
        host = "pal:resident"
        digest = runtime_spec_hash(registry, identity_parts={"host": host})
        if mode == "native":
            from pal.core.native_resident_manifest import NativeResidentManifest
            from pal.memory.persistence.contracts import NativeRecoveryWire
            manifest = NativeResidentManifest(native, host=host)
            assert manifest.digest(registry) == digest
        else:
            from pal.memory.persistence.owner import snapshot_references

    gc.collect()
    baseline = memory_kib()
    rows = [
        {"turn_id": f"turn-{i}", "state": "settled", "revision": i,
         "metadata": {}, "messages": [
             message_to_payload(LLMMessageIR(
                 MessageRole.USER if j % 2 == 0 else MessageRole.ASSISTANT,
                 (TextPartIR(f"{i}:{j}:" + "x" * text_bytes),),
                 message_id=f"m-{i}-{j}",
             )) for j in range(messages)
         ]}
        for i in range(turns)
    ]
    payload = {
        "l1_turns": rows, "context_epoch": 5,
        "history_root": {"incarnation": "synthetic", "left_generation": 2,
                         "cut": {"turn_count": turns // 2, "intra_messages": 0,
                                 "revision": 3, "cut_id": "fixed"},
                         "abandoned_run": None},
        "background_handoff_ids": ["synthetic-handoff"],
        "compaction_receipts": {},
    }
    input_digest = canonical_digest(payload)
    if wire_mode:
        raw = msgpack.packb({"schema_version": "1", "logical_coroutine_id": host,
                             "workflow_id": host, "stage_key": "snapshot", "sequence": 1,
                             "producer_fencing_token": 1, "runtime_spec_hash": digest,
                             "modules": {"memory": {"schema_version": port.schema_version,
                                                    "payload": payload}}}, use_bin_type=True)
        wire_digest = hashlib.sha256(raw).hexdigest()
        del rows, payload
        gc.collect()
    else:
        wire_digest = None
    cpu = time.process_time()
    wall = time.perf_counter()
    if wire_mode and mode == "native":
        admitted = manifest.admit_detached_recovery(registry, NativeRecoveryWire(1, digest, raw))
        assert not admitted.history.references
        prepared = port.prepare_restore_detached_history(
            admitted.module_snapshot["modules"]["memory"]["payload"], admitted.history)
        del admitted, raw
    elif wire_mode:
        snapshot = msgpack.unpackb(raw, raw=False)
        assert not snapshot_references(snapshot)
        prepared = port.prepare_restore_state(snapshot["modules"]["memory"]["payload"])
        del snapshot, raw
    else:
        prepared = port.prepare_restore_state(payload)
    port.install_prepared_state(prepared)
    elapsed, cpu_elapsed = time.perf_counter() - wall, time.process_time() - cpu
    if not wire_mode:
        del rows, payload
    del prepared
    gc.collect()
    settled = memory_kib()
    if mode == "native":
        assert not service.l1_store.turns._records._views
    # An explicit, unmeasured export establishes parity. Native production
    # is intentionally L2-free; those three empty legacy fields are excluded.
    snapshot = dict(port.snapshot_state())
    for name in ("l2_entries", "l2_top_of_mind_refs", "l2_heat"):
        assert not snapshot.pop(name, None)
    common = json.dumps(snapshot, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()
    return {"mode": mode, "provenance": provenance, "turns": turns,
            "messages": turns * messages, "text_bytes": text_bytes,
            "cpu_seconds": cpu_elapsed, "wall_seconds": elapsed,
            "baseline_kib": baseline, "settled_kib": settled,
            "workload": "wire" if wire_mode else "dto", "wire_sha256": wire_digest,
            "input_sha256": input_digest, "common_bytes": len(common), "common_sha256": hashlib.sha256(common).hexdigest()}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--legacy-tree", type=Path, required=True)
    parser.add_argument("--native-tree", type=Path, required=True)
    parser.add_argument("--image-dir", type=Path, required=True)
    parser.add_argument("--turns", type=int, default=96)
    parser.add_argument("--messages", type=int, default=16)
    parser.add_argument("--text-bytes", type=int, default=8192)
    parser.add_argument("--pairs", type=int, default=2)
    parser.add_argument("--wire", action="store_true")
    parser.add_argument("--worker", choices=("legacy", "native"))
    args = parser.parse_args()
    if min(args.turns, args.messages, args.text_bytes, args.pairs) < 1:
        parser.error("positive workload sizes required")
    legacy, source, image = (p.resolve() for p in (args.legacy_tree, args.native_tree, args.image_dir))
    if args.worker:
        print(json.dumps(worker(args.worker, legacy if args.worker == "legacy" else source,
                                image, args.turns, args.messages, args.text_bytes, args.wire)))
        return
    print(json.dumps({"sources": {
        mode: subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=tree, text=True).strip()
        for mode, tree in (("legacy", legacy), ("native", source))
    }, "native_images": {
        path.name: hashlib.sha256(path.read_bytes()).hexdigest()
        for path in sorted(image.glob("_pal_native_resident*.so"))
    }}), flush=True)
    samples = {"legacy": [], "native": []}
    for pair in range(args.pairs):
        for mode in (("legacy", "native") if pair % 2 == 0 else ("native", "legacy")):
            tree = legacy if mode == "legacy" else source
            env = {**os.environ, "PYTHONPATH": str(tree / "src")}
            if mode == "native":
                env["PYTHONPATH"] = os.pathsep.join((str(image), str(tree / "python")))
            result = subprocess.run([sys.executable, str(Path(__file__).resolve()),
                                     *sys.argv[1:], "--worker", mode],
                                    env=env, cwd=tree, check=True, stdout=subprocess.PIPE, text=True)
            row = json.loads(result.stdout)
            samples[mode].append(row)
            print(json.dumps(row), flush=True)
        a, b = samples["legacy"][-1], samples["native"][-1]
        if any(a[key] != b[key] for key in ("input_sha256", "wire_sha256", "common_sha256", "common_bytes")):
            raise RuntimeError("independent legacy/native persisted facts differ")
    print(json.dumps({"median": {
        mode: {
            **{key: statistics.median(row[key] for row in rows)
               for key in ("cpu_seconds", "wall_seconds")},
            **{key: {metric: statistics.median(row[key][metric] for row in rows)
                     for metric in ("Rss", "Pss")}
               for key in ("baseline_kib", "settled_kib")},
        }
        for mode, rows in samples.items()
    }, "parity": True}))


if __name__ == "__main__":
    main()
