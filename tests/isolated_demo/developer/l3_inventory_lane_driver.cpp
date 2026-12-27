#include "../../../src/history/l3_inventory_lane.hpp"
#include "../../../src/bootstrap/runtime_root_lease.hpp"
#include <cassert>
#include <poll.h>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native L3 inventory lane test must compile without exceptions
#endif
namespace {
namespace refresh = pal::native_v1::memory::index_refresh;
// Only the lane's worker writes this probe. The test reads it after
// joining the exact ticket through the FF completion queue.
struct Probe {
    mutable bool retired = false;
};
using Signal = lease::access::shared_access<Probe const>;
struct Detached final : refresh::Dispatch {
    Signal probe;
    std::string provider;
    Detached(Signal signal, std::string id) : probe(std::move(signal)), provider(std::move(id)) {}
    void start(uv_loop_s* loop, std::unique_ptr<refresh::Reply> reply) noexcept override {
        assert(loop && probe->retired);
        reply->finish({refresh::Code::completed, std::move(provider), "detached", {}});
    }
};
struct Refresh final : refresh::Operation {
    Signal probe;
    refresh::Binding target;
    bool detached;
    Refresh(Signal signal, refresh::Binding binding, bool async)
        : probe(std::move(signal)), target(std::move(binding)), detached(async) {}
    ~Refresh() override {
        assert(!probe->retired);
        probe->retired = true;
    }
    refresh::Binding binding() const noexcept override {
        return target;
    }
    std::unique_ptr<refresh::Dispatch> detach(refresh::Request request) noexcept override {
        assert(request.provider == target.provider);
        if (!detached)
            return {};
        return std::make_unique<Detached>(probe, target.provider);
    }
    refresh::Receipt invoke(refresh::Request request) noexcept override {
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
    auto job = [&]() { return l3::InspectionJob{argv[1], held->directory(), {}}; };
    auto submitted = lane.submit(job());
    assert(submitted.failure.ok() && submitted.ticket.value);
    assert(lane.submit(job()).failure.code == p::Code::busy);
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
    auto catalogue = job();
    catalogue.kind = l3::InspectionKind::providers;
    auto second = lane.submit(std::move(catalogue));
    assert(second.failure.ok() && second.ticket == p::JournalNumber{submitted.ticket.value + 1});
    auto joined = lane.failed_wait(second.ticket, EIO);
    assert(joined.transport.code == p::Code::io && joined.joined &&
           std::holds_alternative<l3::ProviderSnapshot>(*joined.joined));
    assert(!lane.submit(job()).failure.ok());
    assert(lane.close().ok());
    auto* current = std::get_if<l3::ProviderSnapshot>(&*joined.joined);
    assert(current && !current->provider.empty());
    l3::Lane refreshes;
    assert(refreshes.status().ok());
    pollfd ready{refreshes.wake_fd(), POLLIN, 0};
    for (bool detached : {false, true}) {
        for (bool stale_binding : {true, false}) {
            Probe probe;
            auto signal = lease::access::make_ro(std::as_const(probe));
            auto input = job();
            input.kind = l3::InspectionKind::refresh;
            input.refresh.emplace();
            refresh::Binding target{argv[1], current->provider,
                                    stale_binding ? "not-current" : current->generation};
            input.operation = std::make_unique<Refresh>(signal, std::move(target), detached);
            auto accepted = refreshes.submit(std::move(input));
            assert(accepted.failure.ok());
            assert(::poll(&ready, 1, 10000) == 1);
            auto result = refreshes.take(accepted.ticket);
            assert(result.ready && result.transport.ok() && signal->retired);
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
