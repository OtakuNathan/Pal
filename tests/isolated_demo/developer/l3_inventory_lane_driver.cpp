#include "../../../experiments/native_core/history/l3_inventory_lane.hpp"
#include "../../../experiments/native_core/bootstrap/runtime_root_lease.hpp"
#include <cassert>
#include <poll.h>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native L3 inventory lane test must compile without exceptions
#endif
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
    assert(held->close().ok());
}
