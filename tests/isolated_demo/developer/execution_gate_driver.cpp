#include "lifecycle_lane.hpp"
#include <poll.h>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <thread>
#include <vector>
#include <utility>
#include <filesystem>
#include <fstream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native lifecycle gate driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution;
void check(bool value, std::source_location loc = std::source_location::current()) {
    if (!value) {
        std::cerr << "native lifecycle gate contract failed at line " << loc.line() << "\n";
        std::abort();
    }
}
struct ReceiptSocket {
    int fd = -1;
    GateTicketNumber ticket;
    ReceiptSocket() = default;
    ReceiptSocket(ReceiptSocket const&) = delete;
    ReceiptSocket(ReceiptSocket&& other) noexcept
        : fd(std::exchange(other.fd, -1)), ticket(other.ticket) {}
    ~ReceiptSocket() {
        if (fd >= 0)
            ::close(fd);
    }
    void drop() noexcept {
        if (fd >= 0)
            ::close(std::exchange(fd, -1));
    }
    bool ready(int ms) const {
        pollfd p{fd, POLLIN, 0};
        return ::poll(&p, 1, ms) == 1;
    }
    GateCode receive() const {
        check(ready(2000));
        unsigned char byte = 255;
        check(::recv(fd, &byte, 1, 0) == 1);
        return static_cast<GateCode>(byte);
    }
};
ReceiptSocket request(GateLane& lane, GateMode mode, MountNumber mount = {}) {
    int pair[2];
    check(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    auto offered = lane.submit(mode, pair[1], mount);
    ::close(pair[1]);
    check(offered.code == GateCode::ok && offered.ticket.value > 0);
    ReceiptSocket result;
    result.fd = pair[0];
    result.ticket = offered.ticket;
    return result;
}
void terminal_refusal_order() {
    struct Probe final : GrantNotice {
        bool& published;
        explicit Probe(bool& flag) : published(flag) {}
        bool deliver(GateCode code) noexcept override {
            check(code == GateCode::wrong_mount && !published);
            published = true;
            return true;
        }
    };
    RegistryAuthority registry;
    auto registry_writer = lease::access::make_rw(registry);
    GateAuthority gate;
    bool published = false;
    check(gate.request(registry_writer.borrow_ro(), {1}, GateMode::shared,
                       std::make_unique<Probe>(published), {999}) == GateCode::ok);
    check(!published && gate.size() == 0);
    check(registry_writer->prepare().code == GateCode::ok);
    gate.publish_refusals();
    check(published && gate.snapshot().readers == 0);
    GateLane lane(2);
    auto stale = request(lane, GateMode::shared, {999});
    check(stale.receive() == GateCode::wrong_mount);
    check(lane.close() == GateCode::ok);
}
struct FilePending {
    GateLane& lane;
    int fd = -1;
    file_execution::Ticket ticket;
    FilePending(GateLane& owner, file_execution::Request request) : lane(owner) {
        int pair[2];
        check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair) == 0);
        fd = pair[0];
        request.notice_fd = pair[1];
        auto result = lane.file_registry_submit(std::move(request));
        ::close(pair[1]);
        check(result.code == logical::Code::ok);
        ticket = result.task;
    }
    FilePending(FilePending const&) = delete;
    ~FilePending() {
        if (fd >= 0)
            ::close(fd);
    }
    file_execution::Output take() {
        pollfd wait{fd, POLLIN, 0};
        check(::poll(&wait, 1, 5000) == 1);
        unsigned char wake = 0;
        check(::recv(fd, &wake, 1, MSG_DONTWAIT) == 1 && wake == 1);
        auto result = lane.file_registry_take(ticket);
        check(result.code == logical::Code::ok);
        return std::move(result.value);
    }
    void feedback(std::uint64_t kind = 0, std::uint64_t helper_kind = 0) {
        auto result = lane.file_registry_feedback({ticket, kind, {}, helper_kind, true});
        check(result.code == logical::Code::ok && result.value);
    }
    void done() {
        feedback();
        auto output = take();
        check(output.code == logical::Code::ok && output.policy == file_registry::Error::none);
    }
};
void local_file_async() {
    uv_fs_t temporary{};
    auto pattern = (std::filesystem::temp_directory_path() / "pal-gate-files-XXXXXX").string();
    check(uv_fs_mkdtemp(nullptr, &temporary, pattern.c_str(), nullptr) == 0);
    std::filesystem::path root(temporary.path);
    uv_fs_req_cleanup(&temporary);
    auto applied = [](file_execution::Output const& output) {
        check(output.code == logical::Code::ok && output.policy == file_registry::Error::none);
        auto const& value = std::get<file_mutation::Result>(output.value);
        check(value.context && value.context->effect.applied &&
              value.context->effect.directory_synced);
    };
    auto receipt = [](file_execution::Output const& output) {
        check(output.code == logical::Code::ok && output.value.index() == 5);
        auto const& value = std::get<std::optional<file_registry::Effect>>(output.value);
        check(value && value->physical.applied && value->physical.directory_synced);
    };
    GateLane lane(8);
    auto store = lane.logical_create();
    auto other = lane.logical_create();
    check(store.code == logical::Code::ok && other.code == logical::Code::ok);
    for (auto id : {store.value, other.value}) {
        auto begun = lane.logical_call<logical::Receipt<logical::Context>>(
            id, [](logical::Store& value) { return value.begin({"session", "input", 5}); });
        check(begun.code == logical::Code::ok);
    }
    auto write = [&](std::string operation, logical::StoreNumber id, bool helper = false) {
        auto path = (root / operation).string();
        file_execution::Request request;
        request.kind = 3;
        request.begin = {"session", 0, operation, "write"};
        request.helper = helper;
        request.mutation =
            file_mutation::Request{id,
                                   {{"session", path, std::string(64, '0')}, {}},
                                   {{path}, 0},
                                   {0, path, {}, {"native content\n"}},
                                   {{path}, {(root / "locks").string()}, 2, {}, {}, false}};
        return request;
    };
    {
        FilePending first(lane, write("first", store.value));
        applied(first.take());
        FilePending queued(lane, write("queued", store.value));
        FilePending independent(lane, write("independent", other.value));
        applied(independent.take());
        check(lane.close() == GateCode::busy);
        check(lane.logical_retire(store.value).code == logical::Code::full);
        check(lane.file_registry_cancel({"session", "queued"}).value);
        // A cancellation does not overtake the earlier same-store metadata turn.
        first.feedback(3);
        receipt(first.take());
        first.done();
        auto cancelled = queued.take();
        check(std::get<file_mutation::Result>(cancelled.value).cancellation !=
              file_cancellation::Kind::none);
        check(!std::filesystem::exists(root / "queued"));
        queued.done();
        independent.done();
        // Querying the original ticket after ACK is read-only and keeps APPLIED.
        first.feedback(3);
        receipt(first.take());
        check(lane.logical_retire(store.value).code == logical::Code::ok);
    }
    {
        FilePending helper(lane, write("helper", other.value, true));
        check(std::get<file_mutation::Prepared>(helper.take().value).intent);
        check(lane.logical_retire(other.value).code == logical::Code::full);
        helper.feedback(1);
        check(std::get<file_mutation::Claimed>(helper.take().value).accepted);
        {
            std::ofstream file(root / "helper");
            file << "native content\n";
        }
        helper.feedback(2);
        applied(helper.take());
        helper.feedback(3);
        receipt(helper.take());
        helper.done();
        check(lane.logical_retire(other.value).code == logical::Code::ok);
    }
    check(lane.retire() == GateCode::ok);
    check(lane.file_registry_take({}).code == logical::Code::closed);
    // Forced retirement joins abandoned native work/polls without a host ACK.
    {
        GateLane forced(8);
        auto id = forced.logical_create().value;
        check(
            forced
                .logical_call<logical::Receipt<logical::Context>>(
                    id, [](logical::Store& value) { return value.begin({"session", "input", 5}); })
                .code == logical::Code::ok);
        FilePending abandoned(forced, write("abandoned", id));
        check(forced.retire() == GateCode::ok);
    }
    std::filesystem::remove_all(root);
}
int main() {
    local_file_async();
    terminal_refusal_order();
    GateLane bad(0);
    check(bad.status() == GateCode::invalid);
    GateLane lane(8);
    check(lane.status() == GateCode::ok);
    auto one = request(lane, GateMode::shared);
    check(one.receive() == GateCode::ok);
    auto writer = request(lane, GateMode::exclusive);
    auto two = request(lane, GateMode::shared);
    auto queued = lane.snapshot();
    check(queued.code == GateCode::ok && queued.readers == 1 && queued.waiting_readers == 1 &&
          queued.waiting_writers == 1);
    check(!writer.ready(0) && !two.ready(0));
    check(lane.close() == GateCode::busy);
    check(lane.release(one.ticket) == GateCode::ok);
    check(writer.receive() == GateCode::ok && !two.ready(0));
    check(lane.snapshot().writer);
    check(lane.release(writer.ticket) == GateCode::ok);
    check(two.receive() == GateCode::ok);
    check(lane.release(two.ticket) == GateCode::ok);
    check(lane.release(two.ticket) == GateCode::wrong_ticket);
    auto held = request(lane, GateMode::exclusive);
    check(held.receive() == GateCode::ok);
    auto lost = request(lane, GateMode::shared);
    check(lane.snapshot().waiting_readers == 1);
    lost.drop();
    check(lane.release(held.ticket) == GateCode::ok);
    auto clean = lane.snapshot();
    check(clean.readers == 0 && !clean.writer && clean.lost_receivers == 1);
    auto another = request(lane, GateMode::exclusive);
    check(another.receive() == GateCode::ok);
    auto abandoned = request(lane, GateMode::shared);
    check(lane.abandon(abandoned.ticket) == GateCode::ok);
    check(lane.snapshot().waiting_readers == 0);
    check(lane.release(another.ticket) == GateCode::ok);
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i)
        readers.emplace_back([&] {
            for (int n = 0; n < 100; ++n) {
                auto r = request(lane, GateMode::shared);
                check(r.receive() == GateCode::ok);
                check(lane.release(r.ticket) == GateCode::ok);
            }
        });
    for (auto& reader : readers)
        reader.join();
    check(lane.snapshot().readers == 0);
    check(lane.close() == GateCode::ok);
    check(lane.snapshot().code == GateCode::closed);
    GateLane tiny(1);
    auto only = request(tiny, GateMode::shared);
    check(only.receive() == GateCode::ok);
    int pair[2];
    check(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    check(tiny.submit(GateMode::exclusive, pair[1]).code == GateCode::full);
    ::close(pair[0]);
    ::close(pair[1]);
    check(tiny.release(only.ticket) == GateCode::ok);
    check(tiny.close() == GateCode::ok);
    GateLane registry(8);
    check(registry.registry_snapshot().generation == 0);
    auto old = registry.prepare_mount(), kept = registry.prepare_mount(),
         fresh = registry.prepare_mount(), private_mount = registry.prepare_mount();
    check(old.code == GateCode::ok && kept.code == GateCode::ok && fresh.code == GateCode::ok &&
          private_mount.code == GateCode::ok);
    check(registry.admit_mount(old.mount) == GateCode::withdrawn);
    check(registry.publish({0, 1, {old.mount, kept.mount}}).code == GateCode::ok);
    check(registry.admit_mount(old.mount) == GateCode::ok &&
          registry.admit_mount(kept.mount) == GateCode::ok);
    check(registry.activate_private(private_mount.mount) == GateCode::ok);
    check(registry.publish({1, 2, {private_mount.mount}}).code == GateCode::wrong_phase);
    check(registry.publish({0, 1, {fresh.mount}}).code == GateCode::conflict);
    check(registry.publish({1, 2, {fresh.mount, fresh.mount}}).code == GateCode::invalid);
    check(registry.registry_snapshot().generation == 1 &&
          registry.admit_mount(old.mount) == GateCode::ok);
    // A grant already issued before revocation remains a lease owned by
    // that worker. A queued call to the same incarnation must be refused.
    auto admitted = request(registry, GateMode::shared, old.mount);
    check(admitted.receive() == GateCode::ok);
    auto fence = request(registry, GateMode::exclusive);
    auto stale = request(registry, GateMode::shared, old.mount);
    check(registry.snapshot().waiting_readers == 1 && registry.snapshot().waiting_writers == 1);
    check(registry.publish({1, 2, {kept.mount, fresh.mount}}).code == GateCode::ok);
    check(registry.admit_mount(old.mount) == GateCode::withdrawn &&
          registry.admit_mount(fresh.mount) == GateCode::ok);
    check(registry.admit_mount(kept.mount) == GateCode::ok &&
          registry.admit_mount(private_mount.mount) == GateCode::ok);
    check(registry.publish({2, 3, {old.mount}}).code == GateCode::wrong_mount);
    check(registry.snapshot().readers == 1 && registry.release(admitted.ticket) == GateCode::ok);
    check(fence.receive() == GateCode::ok);
    check(registry.release(fence.ticket) == GateCode::ok);
    check(stale.receive() == GateCode::withdrawn &&
          registry.release(stale.ticket) == GateCode::wrong_ticket);
    check(registry.revoke_mount(kept.mount) == GateCode::ok);
    check(registry.publish({2, 3, {kept.mount}}).code == GateCode::ok);
    check(registry.admit_mount(kept.mount) == GateCode::withdrawn &&
          registry.admit_mount(fresh.mount) == GateCode::withdrawn);
    check(registry.revoke_mount(private_mount.mount) == GateCode::ok);
    check(registry.activate_private(private_mount.mount) == GateCode::wrong_mount);
    check(registry.snapshot().readers == 0 && registry.close() == GateCode::ok);
    GateLane disabled(2);
    check(disabled.prepare_worker({}).code == GateCode::unavailable &&
          disabled.close() == GateCode::ok);
    GateLane work(4, 2);
    check(work.status() == GateCode::ok);
    check(work.prepare_worker({999}).code == GateCode::wrong_ticket);
    auto parent = request(work, GateMode::shared);
    check(parent.receive() == GateCode::ok);
    auto running = work.prepare_worker(parent.ticket);
    check(running.code == GateCode::ok && work.claim_worker(running.worker) == GateCode::ok);
    check(work.claim_worker(running.worker) == GateCode::wrong_phase);
    check(work.release(parent.ticket) == GateCode::busy &&
          work.abandon(parent.ticket) == GateCode::busy);
    check(work.cancel_worker(running.worker) == GateCode::ok &&
          work.cancel_worker(running.worker) == GateCode::ok);
    check(work.settle_worker(running.worker, WorkerObservation::skipped).code ==
          GateCode::wrong_phase);
    auto queued_worker = work.prepare_worker(parent.ticket);
    check(queued_worker.code == GateCode::ok);
    check(work.prepare_worker(parent.ticket).code == GateCode::full);
    check(work.cancel_worker(queued_worker.worker) == GateCode::ok);
    check(work.claim_worker(queued_worker.worker) == GateCode::cancelled);
    check(work.settle_worker(queued_worker.worker, WorkerObservation::returned).code ==
          GateCode::wrong_phase);
    auto skipped = work.settle_worker(queued_worker.worker, WorkerObservation::skipped);
    check(skipped.code == GateCode::ok && skipped.cancelled);
    check(work.release(parent.ticket) == GateCode::busy);
    auto returned = work.settle_worker(running.worker, WorkerObservation::returned);
    check(returned.code == GateCode::ok && returned.cancelled);
    check(work.settle_worker(running.worker, WorkerObservation::raised).code ==
          GateCode::wrong_worker);
    check(work.release(parent.ticket) == GateCode::ok);
    auto detached = work.prepare_worker({});
    check(detached.code == GateCode::ok && work.close() == GateCode::busy);
    auto refused = work.settle_worker(detached.worker, WorkerObservation::submission_failed);
    check(refused.code == GateCode::ok && !refused.cancelled);
    check(work.close() == GateCode::ok);

    std::cout
        << "FF native lifecycle: writer preference, exact receipts, lost receiver and close passed\n";
}
