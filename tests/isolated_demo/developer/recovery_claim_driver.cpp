#include "recovery_grant.hpp"
#include "recovery_binding.hpp"
#include <algorithm>
#include <barrier>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>
namespace m = pal::native_v1::model;
namespace ir = pal::native_v1::ir;
static void concurrent_owner_ids() {
    constexpr std::size_t producers = 8, each = 2048;
    std::vector<std::uint64_t> all(producers * each);
    std::barrier start(static_cast<std::ptrdiff_t>(producers));
    {
        std::vector<std::jthread> workers;
        for (std::size_t i = 0; i < producers; ++i)
            workers.emplace_back([i, &start, &all] {
                start.arrive_and_wait();
                for (std::size_t n = 0; n < each; ++n) {
                    auto id = m::RecoveryOwnerId::mint();
                    if (!id || !id->value() || (n && all[i * each + n - 1] >= id->value()))
                        std::abort();
                    all[i * each + n] = id->value();
                }
            });
    }
    std::sort(all.begin(), all.end());
    for (std::size_t i = 1; i < all.size(); ++i)
        if (all[i] != all[i - 1] + 1)
            std::abort();
}
int main() {
    concurrent_owner_ids();
    auto owner = m::RecoveryOwnerId::mint();
    if (!owner)
        return 1;
    auto binding = m::RecoveryBindingRef::make(*owner, m::BoundService{}, std::string("loopback"),
                                               m::Generate{}, ir::ResponseRef{});
    // An already admitted invocation remains valid while future ones
    // lose authority, even with an independent generation pin.
    std::optional<m::RecoveryIssuer> issuer(std::in_place, binding);
    auto stale = issuer->issue();
    auto admitted = stale->lock();
    issuer.reset();
    if (stale->lock() || admitted != binding)
        return 2;
    if (binding.use_count() != 2)
        return 4;
    // Race actual readers against image retirement. Either order wins,
    // but a reader may never reacquire after observing retirement.
    for (int round = 0; round < 24; ++round) {
        issuer.emplace(binding);
        auto ticket = issuer->issue();
        std::barrier ready(5);
        std::vector<std::jthread> readers;
        for (int i = 0; i < 4; ++i) {
            readers.emplace_back([ticket, binding, start = &ready]() {
                if (ticket->lock() != binding)
                    std::abort();
                start->arrive_and_wait();
                bool closed = false;
                for (int j = 0; j < 64; ++j) {
                    auto pin = ticket->lock();
                    if (pin && (closed || pin != binding))
                        std::abort();
                    if (!pin)
                        closed = true;
                }
            });
        }
        ready.arrive_and_wait();
        issuer.reset();
        readers.clear();
        if (ticket->lock() || stale->lock() || binding.use_count() != 2)
            return 3;
    }
    std::cout << "recovery claim revocation and concurrent retirement verified\n";
}
