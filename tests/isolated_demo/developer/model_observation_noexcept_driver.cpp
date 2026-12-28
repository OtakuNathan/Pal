#include "async_observation.hpp"
#include <cstdlib>
#include <poll.h>
#include <semaphore>
#include <thread>
namespace m = pal::native_v1::model;
void check(bool value) {
    if (!value)
        std::abort();
}
void frame_capture_contract() {
    m::BoundedDiagnosticFrames value;
    std::string first(128, 'a');
    auto address = first.data();
    value.observe(std::move(first));
    value.observe("x");
    auto captured = std::move(value).detach();
    check(captured->total == 2 && !captured->dropped && !captured->truncated &&
          captured->frames.size() == 2);
    check(captured->frames[0].data.data() == address && captured->frames[1].sequence == 1);
    m::BoundedDiagnosticFrames bounded;
    for (int i = 0; i < 10; ++i)
        bounded.observe(std::string(300000, char('a' + i)));
    auto tail = std::move(bounded).detach();
    check(tail->total == 10 && tail->dropped == 4 && tail->frames.size() == 6);
    check(tail->frames.front().sequence == 4 && tail->frames.back().data.front() == 'j');
    m::BoundedDiagnosticFrames huge;
    std::string large(3 * 1024 * 1024, 'p');
    large.back() = 'q';
    huge.observe(std::move(large));
    auto trunc = std::move(huge).detach();
    check(trunc->total == 1 && trunc->truncated == 1 &&
          trunc->frames.front().original_bytes == 3 * 1024 * 1024);
    check(trunc->frames.front().truncated && trunc->frames.front().data.size() == 256 * 1024 &&
          trunc->frames.front().data.back() == 'q');
    m::BoundedDiagnosticFrames excess_capacity;
    std::string small("payload");
    small.reserve(3 * 1024 * 1024);
    excess_capacity.observe(std::move(small));
    auto pinned = std::move(excess_capacity).detach();
    check(pinned->frames.front().data == "payload" &&
          pinned->frames.front().data.capacity() < 1024);
    m::BoundedDiagnosticFrames many;
    for (int i = 0; i < 9000; ++i)
        many.observe("x");
    auto limited = std::move(many).detach();
    check(limited->total == 9000 && limited->frames.size() == 8192 && limited->dropped == 808 &&
          limited->frames.front().sequence == 808);
}
int main(int argc, char** argv) {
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
        std::binary_semaphore ready{0};
        std::thread producer([port = channel->producer(admitted.ticket), &channel,
                              ticket = admitted.ticket, &ready] {
            check(channel->preview().status.code == m::PollCode::wrong_owner);
            check(channel->take(ticket).status.code == m::PollCode::wrong_owner);
            ready.acquire();
            port.complete(m::HostObservation(m::Activity{200, {}}));
        });
        ready.release();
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
        auto port = owned->producer(admitted.ticket);
        std::thread tail([port] { port.complete(m::HostObservation(m::Cancelled{})); });
        pollfd descriptor{opened.fd, POLLIN, 0};
        check(::poll(&descriptor, 1, 1000) == 1);
        check(bool(owned->take(admitted.ticket).value));
        check(bool(owned->close()));
        if (owned->reclaimable())
            owned.reset();
        tail.join();
        if (owned)
            check(owned->reclaimable());
    }
    auto lost = std::make_unique<m::AsyncObservation>();
    auto admission = lost->preview();
    check(lost->admit(admission.ticket));
    std::thread producer([port = lost->producer(admission.ticket)] {
        port.complete(m::HostObservation(m::Cancelled{}));
    });
    producer.join();
    check(lost->after_producer_join() == m::PollRetire::abandoned);
    check(lost->preview().status.code == m::PollCode::unavailable);
}
