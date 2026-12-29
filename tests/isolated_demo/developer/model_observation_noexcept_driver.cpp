#include "async_observation.hpp"
#include <cstdlib>
#include <bit>
#include <cstdint>
#include <poll.h>
#include "pal_native/bind_once.hpp"
#include "fixture_worker.hpp"
#include "../../../src/detail/notification.hpp"
using namespace pal::native_v1;
namespace m = pal::native_v1::model;
void check(bool value) {
    if (!value)
        std::abort();
}
void frame_capture_contract() {
    m::BoundedDiagnosticFrames value;
    std::string first(128, 'a');
    auto address = std::bit_cast<std::uintptr_t>(first.data());
    value.observe(transfer::move(first));
    value.observe("x");
    auto captured = std::exchange(value, {}).detach();
    check(captured->total == 2 && !captured->dropped && !captured->truncated &&
          captured->frames.size() == 2);
    check(std::bit_cast<std::uintptr_t>(captured->frames[0].data.data()) == address &&
          captured->frames[1].sequence == 1);
    m::BoundedDiagnosticFrames bounded;
    for (int i = 0; i < 10; ++i)
        bounded.observe(std::string(300000, static_cast<char>('a' + i)));
    auto tail = std::exchange(bounded, {}).detach();
    check(tail->total == 10 && tail->dropped == 4 && tail->frames.size() == 6);
    check(tail->frames.front().sequence == 4 && tail->frames.back().data.front() == 'j');
    m::BoundedDiagnosticFrames huge;
    std::string large(3 * 1024 * 1024, 'p');
    large.back() = 'q';
    huge.observe(transfer::move(large));
    auto trunc = std::exchange(huge, {}).detach();
    check(trunc->total == 1 && trunc->truncated == 1 &&
          trunc->frames.front().original_bytes == 3 * 1024 * 1024);
    check(trunc->frames.front().truncated && trunc->frames.front().data.size() == 256 * 1024 &&
          trunc->frames.front().data.back() == 'q');
    m::BoundedDiagnosticFrames excess_capacity;
    std::string small("payload");
    small.reserve(3 * 1024 * 1024);
    excess_capacity.observe(transfer::move(small));
    auto pinned = std::exchange(excess_capacity, {}).detach();
    check(pinned->frames.front().data == "payload" &&
          pinned->frames.front().data.capacity() < 1024);
    m::BoundedDiagnosticFrames many;
    for (int i = 0; i < 9000; ++i)
        many.observe("x");
    auto limited = std::exchange(many, {}).detach();
    check(limited->total == 9000 && limited->frames.size() == 8192 && limited->dropped == 808 &&
          limited->frames.front().sequence == 808);
}
void continuation_contract() {
    auto ptr = std::make_unique<int>(11);
    auto callback = ff_static::bind_once(
        [](std::unique_ptr<int> first, std::string prefix, int add) noexcept {
            return *first + add + static_cast<int>(prefix.size());
        },
        transfer::move(ptr), std::string("abc"));
    static_assert(!std::is_copy_constructible_v<decltype(callback)>);
    auto ready = transfer::move(callback);
    check(ready(9) == 23);
    auto copyable = ff_static::bind_once([](std::string value) noexcept { return value; },
                                         std::string("receipt"));
    auto copy = copyable;
    check(copyable() == "receipt" && copy() == "receipt");
}
int main(int argc, char** argv) {
    continuation_contract();
    frame_capture_contract();
    if (argc == 2 && std::string_view(argv[1]) == "--frame-capture")
        return 0;
    auto channel = std::make_unique<m::AsyncObservation>();
    auto opened = channel->opened();
    check(bool(opened.status) && opened.fd >= 0);
    auto refused = channel->preview();
    check(bool(refused.status) && channel->admit(refused.ticket) &&
          channel->refuse(refused.ticket));
    check(channel->take(refused.ticket).status.code == m::PollCode::stale);
    check(channel->reusable() && !channel->pending_receipt());
    for (unsigned i = 0; i < 32; ++i) {
        auto admitted = channel->preview();
        check(bool(admitted.status) && channel->admit(admitted.ticket));
        check(channel->preview().status.code == m::PollCode::busy);
        check(!channel->reusable() && channel->pending_receipt());
        check(channel->close().code == m::PollCode::busy);
        check(channel->take({admitted.ticket.value + 1}).status.code == m::PollCode::stale);
        check(!channel->take(admitted.ticket).value);
        detail::Notification ready;
        fixture::Worker producer([port = channel->producer(admitted.ticket),
                                  channel = channel.get(), ticket = admitted.ticket,
                                  ready = &ready]() noexcept {
            check(channel->preview().status.code == m::PollCode::wrong_owner);
            check(channel->take(ticket).status.code == m::PollCode::wrong_owner);
            while (!ready->sent())
                uv_sleep(1);
            port.complete(m::HostObservation(m::Activity{200, {}}));
        });
        ready.notify();
        pollfd descriptor{opened.fd, POLLIN, 0};
        check(::poll(&descriptor, 1, 1000) == 1 && (descriptor.revents & POLLIN));
        auto joined = channel->take(admitted.ticket);
        check(bool(joined.status) && joined.value.has_value());
        check(std::get<m::Activity>(joined.value->value).http_status == 200);
        check(channel->take(admitted.ticket).status.code == m::PollCode::stale);
        producer.join();
        check(channel->reusable() && !channel->pending_receipt());
        descriptor.revents = 0;
        check(::poll(&descriptor, 1, 0) == 0); // no stale readiness credit
    }
    check(bool(channel->close()));
    check(channel->preview().status.code == m::PollCode::unavailable);
    // Retire the public entry immediately on the wake, not on thread join.
    // The final producer access is a separate release-published receipt.
    for (unsigned i = 0; i < 256; ++i) {
        auto owned = std::make_unique<m::AsyncObservation>();
        auto opened = owned->opened();
        auto admitted = owned->preview();
        check(owned->admit(admitted.ticket));
        check(!owned->reclaimable());
        {
            auto port = owned->producer(admitted.ticket);
            fixture::Worker tail(
                [port]() noexcept { port.complete(m::HostObservation(m::Cancelled{})); });
            pollfd descriptor{opened.fd, POLLIN, 0};
            check(::poll(&descriptor, 1, 1000) == 1);
            check(bool(owned->take(admitted.ticket).value));
            check(bool(owned->close()));
            if (owned->reclaimable())
                owned.reset();
        } // Worker joins after the reclaimability check, including early retirement.
        if (owned)
            check(owned->reclaimable());
    }
    auto lost = std::make_unique<m::AsyncObservation>();
    auto admission = lost->preview();
    check(lost->admit(admission.ticket));
    fixture::Worker producer([port = lost->producer(admission.ticket)]() noexcept {
        port.complete(m::HostObservation(m::Cancelled{}));
    });
    producer.join();
    check(lost->after_producer_join() == m::PollRetire::abandoned);
    check(lost->preview().status.code == m::PollCode::unavailable);
}
