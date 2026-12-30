#include "../../../src/history/l3_inventory_lane.hpp"
#include "../../../src/bootstrap/runtime_root_lease.hpp"
#include <cassert>
#include <poll.h>
#include <stop_token>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native L3 inventory lane test must compile without exceptions
#endif
namespace transfer = pal::native_v1::transfer;
namespace port = pal::native_v1::port;
namespace {
namespace refresh = pal::native_v1::memory::index_refresh;
// Only the storage worker owns retirement. Detached work and the test can
// observe it, but neither can signal it on the operation's behalf.
struct Detached final {
    std::stop_token retired;
    std::string provider;
    Detached(std::stop_token signal, std::string id)
        : retired(transfer::move(signal)), provider(transfer::move(id)) {}
    void start(uv_loop_s* loop, port::Owner<refresh::Reply> reply) noexcept {
        assert(loop && retired.stop_requested());
        reply->finish(refresh::Receipt{
            refresh::Code::completed, std::exchange(provider, {}), "detached", {}});
    }
};
struct Refresh final {
    std::stop_source retire;
    refresh::Binding target;
    bool detached;
    Refresh(std::stop_source signal, refresh::Binding binding, bool async)
        : retire(transfer::move(signal)), target(transfer::move(binding)), detached(async) {}
    ~Refresh() {
        auto first = retire.request_stop();
        assert(first);
    }
    refresh::Binding binding() const noexcept {
        return target;
    }
    port::Owner<refresh::Dispatch> detach(refresh::Request request) noexcept {
        assert(request.provider == target.provider);
        if (!detached)
            return {};
        return port::make<refresh::Dispatch, Detached>(retire.get_token(), target.provider);
    }
    refresh::Receipt invoke(refresh::Request request) noexcept {
        assert(!detached && request.provider == target.provider);
        return {refresh::Code::completed, target.provider, "inline", {}};
    }
};
}
int main(int argc, char** argv) {
    namespace l3 = pal::native_v1::memory::l3_inventory;
    namespace p = pal::native_v1::persistence;
    namespace b = pal::native_v1::bootstrap;
    if (argc != 2)
        return 2;
    auto lease = b::RuntimeRootLease::acquire(argv[1]);
    auto* held = std::get_if<b::RuntimeRootLease>(&lease);
    assert(held);
    l3::Lane lane;
    assert(lane.status().ok());
    auto job = [argv, held](l3::InspectionKind kind) {
        return l3::InspectionJob{argv[1], held->directory(), {}, kind, {}, {}, {}};
    };
    auto submitted = lane.submit(job(l3::InspectionKind::inventory));
    assert(submitted.failure.ok() && submitted.ticket.value);
    assert(lane.submit(job(l3::InspectionKind::inventory)).failure.code == p::Code::busy);
    assert(lane.close().code == p::Code::busy);
    auto stale = lane.take(p::JournalNumber{submitted.ticket.value + 1});
    assert(stale.transport.code == p::Code::stale && !stale.ready);
    pollfd descriptor{lane.wake_fd(), POLLIN, 0};
    assert(::poll(&descriptor, 1, 10000) == 1);
    auto taken = lane.take(submitted.ticket);
    assert(taken.transport.ok() && taken.ready);
    auto* snapshot = std::get_if<l3::Snapshot>(&taken.reply);
    assert(snapshot && snapshot->generation == "initial" && snapshot->counts.facts == 1);
    assert(lane.take(submitted.ticket).transport.code == p::Code::stale);
    auto second = lane.submit(job(l3::InspectionKind::providers));
    assert(second.failure.ok() && second.ticket == p::JournalNumber{submitted.ticket.value + 1});
    auto joined = lane.failed_wait(second.ticket, EIO);
    assert(joined.transport.code == p::Code::io && joined.joined &&
           std::holds_alternative<l3::ProviderSnapshot>(*joined.joined));
    assert(!lane.submit(job(l3::InspectionKind::inventory)).failure.ok());
    assert(lane.close().ok());
    auto* current = std::get_if<l3::ProviderSnapshot>(&*joined.joined);
    assert(current && !current->provider.empty());
    l3::Lane refreshes;
    assert(refreshes.status().ok());
    pollfd ready{refreshes.wake_fd(), POLLIN, 0};
    for (bool detached : {false, true}) {
        for (bool stale_binding : {true, false}) {
            std::stop_source retire;
            auto retired = retire.get_token();
            refresh::Binding target{argv[1], current->provider,
                                    stale_binding ? "not-current" : current->generation};
            l3::InspectionJob input{argv[1],
                                    held->directory(),
                                    {},
                                    l3::InspectionKind::refresh,
                                    refresh::Request{},
                                    port::make<refresh::Operation, Refresh>(
                                        transfer::move(retire), transfer::move(target), detached),
                                    {}};
            auto accepted = refreshes.submit(transfer::move(input));
            assert(accepted.failure.ok());
            assert(::poll(&ready, 1, 10000) == 1);
            auto result = refreshes.take(accepted.ticket);
            assert(result.ready && result.transport.ok() && retired.stop_requested());
            auto* receipt = std::get_if<refresh::Receipt>(&result.reply);
            assert(receipt);
            if (stale_binding)
                assert(receipt->code == refresh::Code::refused);
            else
                assert(receipt->code == refresh::Code::completed &&
                       receipt->state == (detached ? "detached" : "inline"));
        }
    }
    assert(refreshes.close().ok());
    assert(held->close().ok());
}
