#include "concurrent_probe.hpp"
#include "blocking_replies.hpp"
#include <sys/wait.h>
#include <unistd.h>
#include <exception>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using Pool = pal::native_v1::detail::BlockingReplies<16, 128>;
void check(bool value) {
    if (!value)
        std::abort();
}

// Invariant failures must reject duplicate, stale, or mistyped receipts
// before an unrelated live caller can observe a result.
template <class F> void rejects(F exercise) {
    const pid_t child = ::fork();
    check(child >= 0);
    if (child == 0) {
        std::set_terminate([] { ::_exit(71); });
        Pool pool(1);
        auto ticket = pool.try_reserve();
        check(ticket.has_value());
        exercise(&pool, *ticket);
        ::_exit(0);
    }
    int status{};
    check(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 71);
}

int main() {
    rejects([](Pool* pool, Pool::Ticket ticket) {
        pool->complete(ticket, 1);
        pool->complete(ticket, 2);
    });
    rejects([](Pool* pool, Pool::Ticket ticket) {
        pool->refuse(ticket);
        check(pool->try_reserve().has_value());
        pool->complete(ticket, 1);
    });
    rejects([](Pool* pool, Pool::Ticket ticket) {
        pool->complete(ticket, 1);
        (void)pool->take<float>(ticket);
    });
    check(!Pool(0) && !Pool(17));
    {
        Pool pool(1);
        auto ticket = pool.try_reserve();
        check(ticket.has_value());
        std::array<unsigned char, 128> bytes{};
        bytes.back() = 42;
        pool.complete(*ticket, bytes);
        check(pool.take<decltype(bytes)>(*ticket) == bytes);
    }

    {
        Pool pool(2);
        check(bool(pool));
        auto a = pool.try_reserve();
        auto b = pool.try_reserve();
        check(a && b && a->slot != b->slot && !pool.try_reserve());
        pool.refuse(*a);
        auto c = pool.try_reserve();
        check(c && c->slot == a->slot && c->incarnation != a->incarnation);
        pool.complete(*b, std::make_unique<int>(37));
        check(*pool.take<std::unique_ptr<int>>(*b) == 37);
        pool.complete(*c, std::string("owned value"));
        check(pool.take<std::string>(*c) == "owned value");
    }
    // Four independent synchronous callers and a single FF owner. Credits
    // change consumer threads on reuse; the DTO is moved, never shared.
    Pool pool(8);
    struct Work {
        Pool::Ticket ticket;
        std::uint64_t value;
    };
    flux_foundry::mpmc_queue<Work, 16> work;
    constexpr unsigned callers = 4, rounds = 3000;
    // Run four simultaneous consumers and the dedicated owner. Joining
    // only after the owner's loop preserves the blocking reply handshake.
    auto consumer = [pool = &pool, work = &work](std::size_t id) {
        auto reserve = [pool] {
            for (;;) {
                if (auto ticket = pool->try_reserve())
                    return *ticket;
                std::this_thread::yield();
            }
        };
        for (unsigned i = 0; i < rounds; ++i) {
            if (i % 7 == 0) {
                // Simulate a rejected FF admission. No result is queued.
                pool->refuse(reserve());
            }
            const auto ticket = reserve();
            auto expected = std::uint64_t(id) * rounds + i;
            work->wait_and_emplace(Work{ticket, expected});
            check(*pool->take<std::unique_ptr<std::uint64_t>>(ticket) == expected);
        }
    };
    pal::native_v1::fixture::concurrent_probe<callers>(consumer, [work = &work, pool = &pool] {
        for (unsigned i = 0; i < callers * rounds; ++i) {
            auto input = work->wait_and_pop();
            pool->complete(input.ticket, std::make_unique<std::uint64_t>(input.value));
        }
    });
    std::vector<Pool::Ticket> all;
    while (auto ticket = pool.try_reserve())
        all.push_back(*ticket);
    check(all.size() == 8);
    for (auto ticket : all)
        pool.refuse(ticket);
}
