#pragma once
#include "pal_native/interop/uv/thread/start.hpp"
#include "pal_native/transfer.hpp"
#include <cstdlib>
#include <type_traits>
#include <uv.h>

namespace fixture {
// A deliberately independent physical worker for races with the FF loop.
// Its address remains stable. A join must precede observing the result.
template <class Job> class Worker final {
    Job job_;
    uv_thread_t thread_{};
    bool joined_{};
    static void run(Worker* worker) noexcept {
        worker->job_();
    }

  public:
    explicit Worker(Job job) noexcept : job_(pal::native_v1::transfer::move(job)) {
        static_assert(std::is_nothrow_invocable_v<Job>);
        if (pal::native_v1::interop::start_thread<Worker, run>(&thread_, this))
            std::abort();
    }
    Worker(Worker const&) = delete;
    Worker& operator=(Worker const&) = delete;
    void join() noexcept {
        if (joined_ || uv_thread_join(&thread_))
            std::abort();
        joined_ = true;
    }
    ~Worker() noexcept {
        if (!joined_)
            join();
    }
};
}
