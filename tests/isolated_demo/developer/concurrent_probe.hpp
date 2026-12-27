#pragma once
#include <array>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <uv.h>

namespace pal::native_v1::fixture {
// Start one independent producer per index, run the observation concurrently
// on the calling lane, then join every producer before returning its inputs.
// A fixed-size fixture keeps the test independent of pool capacity and timing.
template <std::size_t Count, class Producer, class Observe>
void concurrent_probe(Producer produce, Observe observe) {
    static_assert(Count > 0);
    struct Worker {
        Producer producer;
        std::size_t index;
        uv_thread_t thread{};
        static void run(void* data) {
            auto* worker = static_cast<Worker*>(data);
            worker->producer(worker->index);
        }
    };
    std::array<std::optional<Worker>, Count> workers;
    for (std::size_t i = 0; i < Count; ++i) {
        workers[i].emplace(Worker{produce, i});
        auto* worker = &workers[i].value();
        if (uv_thread_create(&worker->thread, &Worker::run, worker) != 0)
            std::abort();
    }
    observe();
    for (std::size_t i = 0; i < Count; ++i)
        if (uv_thread_join(&workers[i]->thread) != 0)
            std::abort();
}
}
