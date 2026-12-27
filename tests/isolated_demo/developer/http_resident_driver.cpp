#include "pal_native/http.hpp"
#include "pal_native/resident.hpp"
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>

using namespace pal::native_v1;
namespace h = pal::native_v1::http;
void check(bool ok) {
    if (!ok)
        std::abort();
}
struct Port final : EffectPort {
    Enqueue submit(Effect) noexcept override {
        return Enqueue::closed;
    }
    void cancel_generation(Ticket) noexcept override {}
};
struct TraceSink final : Observer {
    void observe(Trace) noexcept override {}
};
struct Service final : LoopService, h::Receiver, std::enable_shared_from_this<Service> {
    explicit Service(std::string u, bool c) : url(std::move(u)), cancel(c) {}
    std::string url;
    bool cancel, attached = false, done = false, success = false;
    std::mutex mutex;
    std::condition_variable cv;
    std::unique_ptr<h::Pool> pool;
    h::RequestId id{0};
    std::string body;
    bool attach(uv_loop_s* loop) noexcept override {
        try {
            auto initialized = h::Pool::create(loop, 2, std::nullopt, h::ProxyPolicy::direct);
            if (!initialized)
                return false;
            pool = std::move(initialized.pool);
            h::Request r{"POST",
                         url,
                         {{"X-Arbitrary", "one"}, {"X-Arbitrary", "two"}},
                         std::string("\0\xff\x80", 3)};
            auto result = pool->submit(std::move(r));
            if (!std::holds_alternative<h::RequestId>(result))
                return false;
            id = std::get<h::RequestId>(result);
            if (pool->next(id, h::ReceiverPin::callback(
                                   [target = shared_from_this()](auto reply) noexcept {
                                       target->resume(std::move(reply));
                                   })) != h::NextAdmission::queued)
                return false;
            {
                std::lock_guard lock(mutex);
                attached = true;
            }
            cv.notify_all();
            return true;
        } catch (...) {
            return false;
        }
    }
    void shutdown() noexcept override {
        pool.reset();
    }
    void resume(h::Observation value) noexcept override {
        if (auto* c = std::get_if<h::Chunk>(&value))
            body += c->bytes;
        if (std::holds_alternative<h::End>(value) || std::holds_alternative<h::Cancelled>(value) ||
            std::holds_alternative<h::Failure>(value)) {
            std::lock_guard lock(mutex);
            success = (cancel && std::holds_alternative<h::Cancelled>(value)) ||
                      (!cancel && std::holds_alternative<h::End>(value) &&
                       body == std::string("\0\xff\x80", 3));
            done = true;
            cv.notify_all();
            return;
        }
        if (pool)
            check(pool->next(id, h::ReceiverPin::callback(
                                     [target = shared_from_this()](auto reply) noexcept {
                                         target->resume(std::move(reply));
                                     })) == h::NextAdmission::queued);
    }
};
int main(int argc, char** argv) {
    check(argc == 3);
    auto service = std::make_shared<Service>(argv[1], std::string_view(argv[2]) == "shutdown");
    Port port;
    TraceSink trace;
    auto created = Resident::create(
        {2, 8, 1}, {port.bind_effects(), trace.bind_observer(), {}, service->bind_service()});
    check(std::holds_alternative<std::unique_ptr<Resident>>(created));
    auto& resident = *std::get<std::unique_ptr<Resident>>(created);
    {
        std::unique_lock lock(service->mutex);
        check(
            service->cv.wait_for(lock, std::chrono::seconds(4), [&] { return service->attached; }));
        if (!service->cancel)
            check(
                service->cv.wait_for(lock, std::chrono::seconds(4), [&] { return service->done; }));
    }
    auto drain = resident.stop_and_join();
    check(drain.clean && service->done && service->success);
    std::cout << "passed\n";
}
