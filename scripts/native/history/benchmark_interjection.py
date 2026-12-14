"""Compare both interjection publication paths on the same installed native table."""
import argparse
import json
from statistics import median
from time import perf_counter_ns
from types import SimpleNamespace

from tests.legacy_host.interjection import interjection_input, prepare_interjection_batch
from pal.foundation import EventEnvelope
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.persistence.contracts import RESIDENT_HISTORY
from pal.memory.turn_ir import L1TurnIR, L1TurnStore
from pal.memory.turn_storage import ContextAppend, ContextAppendKind, InterjectionAppend
from pal.shared import ChannelEnvelope, EndpointConfig, EventKind, ResponseHandle, SourceKind


def measure(count: int, text_size: int, samples: int) -> dict:
    import _pal_native_resident as module
    factory = native_turn_table_factory(module)
    context = SimpleNamespace(port_registry={RESIDENT_HISTORY.name: True})
    endpoint = EndpointConfig("local", "fixture", "local")
    handle = ResponseHandle("local", {})
    base = L1TurnIR.begin("turn", user_text="opening", metadata={"conversation_tracking": True})
    envelopes = tuple(ChannelEnvelope(EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind=SourceKind.CHANNEL,
        payload=LLMMessageIR(MessageRole.USER, (TextPartIR("x" * text_size),), message_id=f"member-{i}",
                             metadata={"origin": "fixture"})), endpoint, handle) for i in range(count))
    times = {"python_merge": [], "native_merge": []}
    for sample in range(samples):
        results = []
        order = ("python_merge", "native_merge") if sample % 2 == 0 else ("native_merge", "python_merge")
        for name in order:
            store = L1TurnStore((base,), table_factory=factory)
            start = perf_counter_ns()
            if name == "native_merge":
                members = tuple((interjection_input(item), item.event.created_at) for item in envelopes)
                request = InterjectionAppend(members, True, "published")
            else:
                _, merged = prepare_interjection_batch(context, envelopes)
                request = ContextAppend(ContextAppendKind.USER, (merged,), timestamp="published")
            accepted = store.publish_native_context("turn", request)
            times[name].append((perf_counter_ns() - start) / 1000)
            assert accepted
            results.append(store.get("turn"))
        assert results[0] == results[1]
    return {"members": count, "bytes_per_text": text_size, "samples": samples,
            "median_us": {name: round(median(values), 2) for name, values in times.items()}}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--members", nargs="+", type=int, default=[1, 4, 32])
    parser.add_argument("--text-bytes", type=int, default=1024)
    parser.add_argument("--samples", type=int, default=61)
    args = parser.parse_args()
    if min(*args.members, args.text_bytes, args.samples) <= 0:
        parser.error("positive workload sizes required")
    for count in args.members:
        print(json.dumps(measure(count, args.text_bytes, args.samples)), flush=True)
