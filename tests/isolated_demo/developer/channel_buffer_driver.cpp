#include "delivery_buffer.hpp"
#include <cassert>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Channel delivery storage must compile without exceptions
#endif

int main() {
    using namespace pal::native_v1::channel;
    DeliveryBuffer owner({2, 10});
    auto append = [&](DeliveryKind kind, std::string id, std::string subtype, std::string text,
                      std::uint64_t opaque, bool same, bool owner_same) {
        auto stats = owner.tail().stats;
        DeliverySlot slot;
        slot.payload = stats.next_sequence;
        slot.kind = kind;
        slot.id = "delivery-" + id;
        slot.item_id = std::move(id);
        slot.subtype = std::move(subtype);
        slot.queued_at = static_cast<double>(stats.next_sequence);
        slot.text = std::move(text);
        slot.opaque_bytes = opaque;
        auto result = owner.append({stats.revision, std::move(slot), same, owner_same});
        assert(result.code == BufferCode::ok);
        return result;
    };
    assert(append(DeliveryKind::stream, "a", "text_delta", "hello", 0, false, false).stats.bytes ==
           5);
    auto previous = owner.peek(0).rows[0];
    auto merged = append(DeliveryKind::stream, "b", "text_delta", " world", 0, true, false);
    assert(merged.retired == std::vector<std::uint64_t>{2});
    auto current = owner.peek(0).rows[0];
    assert(current.text == "hello world" && current.id == "a" &&
           current.sequence == previous.sequence && current.queued_at == previous.queued_at);
    assert(current.version != previous.version && merged.stats.overflowed);
    assert(owner.pop({merged.stats.revision, previous.sequence, previous.version}).code ==
           BufferCode::stale);
    assert(append(DeliveryKind::status, "c", "typing_start", "", 2, false, false).stats.count == 2);
    auto replaced = append(DeliveryKind::status, "d", "typing_start", "", 3, true, true);
    assert(replaced.retired == std::vector<std::uint64_t>{3});
    assert(owner.peek(1).rows[0].id == "d" && owner.peek(1).rows[0].sequence == 3);
    assert(append(DeliveryKind::reply, "e", "", "critical", 0, false, false).stats.count == 3);
    auto view = owner.snapshot();
    assert(view.rows.size() == 3 && view.stats.overflowed);
    assert(
        owner.discard_streams({view.stats.revision, {view.rows[0].sequence, view.rows[1].sequence}})
            .code == BufferCode::invalid);
    assert(owner.snapshot().stats.revision == view.stats.revision);
    auto discarded = owner.discard_streams({view.stats.revision, {view.rows[0].sequence}});
    assert(discarded.retired == std::vector<std::uint64_t>{1} && discarded.stats.bytes == 11 &&
           discarded.stats.count == 2);
    for (auto row : owner.snapshot().rows) {
        auto stats = owner.tail().stats;
        auto popped = owner.pop({stats.revision, row.sequence, row.version});
        assert(popped.code == BufferCode::ok &&
               popped.retired == std::vector<std::uint64_t>{row.payload});
    }
    auto empty = owner.tail().stats;
    assert(!empty.count && !empty.bytes && empty.overflowed);
    assert(!owner.reset_pressure(empty.revision).stats.overflowed);
    auto first = append(DeliveryKind::stream, "claim", "text_delta", "first", 0, false, false);
    auto claim = owner.claim({first.stats.revision});
    assert(claim.code == BufferCode::ok && claim.ticket && claim.row && claim.row->text == "first");
    assert(owner.claim({claim.stats.revision}).code == BufferCode::busy);
    auto pending = append(DeliveryKind::stream, "pending", "text_delta", "second", 0, true, false);
    assert(pending.stats.count == 2 && owner.peek(0).rows[0].text == "first");
    assert(owner.drain({pending.stats.revision}).code == BufferCode::busy);
    assert(owner.pop({pending.stats.revision, claim.row->sequence, claim.row->version}).code ==
           BufferCode::busy);
    assert(owner.settle({claim.ticket + 1, true}).code == BufferCode::stale);
    auto removed = owner.discard_streams(
        {pending.stats.revision, {claim.row->sequence, owner.peek(1).rows[0].sequence}});
    assert(removed.code == BufferCode::ok && removed.stats.count == 1 && removed.stats.bytes == 5 &&
           removed.retired.size() == 1);
    auto retained = owner.settle({claim.ticket, false});
    assert(retained.code == BufferCode::ok && retained.stats.count == 1);
    auto again = owner.claim({retained.stats.revision});
    assert(again.ticket != claim.ticket && again.row->version == claim.row->version);
    assert(owner.settle({claim.ticket, true}).code == BufferCode::stale);
    assert(owner.settle({again.ticket, true}).stats.count == 0);

    DeliveryBuffer fifo({1, 10, false});
    DeliverySlot a;
    a.payload = 1;
    a.kind = DeliveryKind::stream;
    a.subtype = "text_delta";
    a.text = "one";
    assert(fifo.append({0, a, false, false}).stats.count == 1);
    a.payload = 2;
    a.text = "two";
    auto second = fifo.append({1, std::move(a), true, false});
    assert(second.stats.count == 2 && fifo.peek(0).rows[0].text == "one" &&
           fifo.peek(1).rows[0].text == "two");
    auto drained = fifo.drain({second.stats.revision});
    assert(drained.code == BufferCode::ok && drained.stats.count == 0 &&
           drained.retired == (std::vector<std::uint64_t>{1, 2}));
    DeliverySlot reply;
    reply.payload = drained.stats.next_sequence;
    reply.kind = DeliveryKind::reply;
    reply.text = "retry";
    reply.id = reply.item_id = "reply";
    auto inserted = fifo.append({drained.stats.revision, reply, false, false});
    assert(inserted.code == BufferCode::ok);
    auto claimed = fifo.claim({inserted.stats.revision});
    assert(claimed.code == BufferCode::ok && claimed.row);
    assert(fifo.retry({claimed.ticket + 1, 20.}).code == BufferCode::stale);
    auto follower = reply;
    follower.payload = inserted.stats.next_sequence;
    follower.id = follower.item_id = "follower";
    follower.text = "next";
    assert(fifo.append({claimed.stats.revision, std::move(follower), false, false}).stats.count ==
           2);
    auto retried = fifo.retry({claimed.ticket, 20.});
    assert(retried.code == BufferCode::ok && retried.retired.empty() && retried.stats.count == 2);
    auto retry_view = fifo.snapshot();
    assert(retry_view.rows[0].id == "follower" && retry_view.rows[1].id == "reply");
    assert(retry_view.rows[1].payload == reply.payload && retry_view.rows[1].attempts == 1 &&
           retry_view.rows[1].text == "retry");
    assert(fifo.retry({claimed.ticket, 21.}).code == BufferCode::stale);
    assert(fifo.observe_failure({"reply", "reason", 100., 60., false}).emit);
    assert(!fifo.observe_failure({"reply", "reason", 130., 60., false}).emit);
    assert(fifo.observe_failure({"reply", "reason", 160., 60., false}).emit);
    assert(fifo.observe_failure({"reply", "changed", 161., 60., false}).emit);
    assert(fifo.observe_failure({"reply", "changed", 0., 60., true}).emit);
    assert(fifo.observe_failure({"reply", "changed", 162., 60., false}).emit);
    assert(fifo.forget_failure({"reply"}).code == BufferCode::ok);
    assert(fifo.observe_failure({"reply", "changed", 163., 60., false}).emit);
}
