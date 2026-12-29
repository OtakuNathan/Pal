#include "published_slots.hpp"
#include <atomic>
#include <algorithm>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using pal::native_v1::detail::PublishedSlots;
void check(bool value) {
    if (!value)
        std::abort();
}
struct Sample {
    unsigned revision = 0;
    std::string text;
    std::vector<unsigned> values;
};
Sample make(unsigned rev) {
    return {rev, std::to_string(rev), std::vector<unsigned>(64, rev)};
}
bool valid(Sample const& v) {
    return v.revision && v.text == std::to_string(v.revision) && v.values.size() == 64 &&
           std::all_of(v.values.begin(), v.values.end(),
                       [rev = v.revision](unsigned x) { return x == rev; });
}

int main() {
    static_assert(LSE_ACCESS_CHECKING);
    PublishedSlots<Sample> slots;
    check(slots.read([](auto slot) { return slot->value().revision; }, 0u) == 0);
    slots.publish(make(1));
    std::atomic<bool> pinned{false}, release{false};
    std::thread slow([&] {
        auto ok = slots.read(
            [&](auto slot) {
                auto const& s = slot->value();
                check(s.revision == 1 && valid(s));
                pinned.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire))
                    std::this_thread::yield();
                return s.revision == 1 && valid(s);
            },
            false);
        check(ok);
    });
    while (!pinned.load(std::memory_order_acquire))
        std::this_thread::yield();
    for (unsigned i = 2; i != 1000; ++i)
        slots.publish(make(i));
    check(slots.storage_count() <= 3);
    release.store(true, std::memory_order_release);
    slow.join();
    std::atomic<bool> stop{false};
    std::vector<std::thread> readers;
    for (unsigned i = 0; i != 4; ++i) {
        readers.emplace_back([&] {
            unsigned last = 0;
            while (!stop.load(std::memory_order_acquire)) {
                auto rev = slots.read(
                    [](auto slot) {
                        auto const& sample = slot->value();
                        check(valid(sample));
                        return sample.revision;
                    },
                    0u);
                check(rev >= last);
                last = rev;
            }
        });
    }
    for (unsigned i = 1000; i != 20000; ++i)
        slots.publish(make(i));
    stop.store(true, std::memory_order_release);
    for (auto& reader : readers)
        reader.join();
    check(slots.read([](auto slot) { return slot->value().revision; }, 0u) == 19999);
    check(slots.storage_count() <= 6);
}
