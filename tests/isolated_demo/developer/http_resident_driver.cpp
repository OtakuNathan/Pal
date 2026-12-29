#include "pal_native/http.hpp"
#include "pal_native/resident.hpp"
#include <chrono>
#include <semaphore>
#include <cstdlib>
#include <iostream>

using namespace pal::native_v1;
namespace h = pal::native_v1::http;
void check(bool ok) {
    if (!ok)
        std::abort();
}
struct Port final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, Port> effects_slot_{this};

  public:
    [[nodiscard]] auto bind_effects() {
        return effects_slot_.bind_effects();
    }
    Enqueue submit(Effect) noexcept {
        return Enqueue::closed;
    }
    void cancel_generation(Ticket) noexcept {}
};
struct TraceSink final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, TraceSink> observer_slot_{this};

  public:
    [[nodiscard]] auto bind_observer() {
        return observer_slot_.bind_observer();
    }
    void observe(Trace) noexcept {}
};
struct Service final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::LoopService, Service> service_slot_{this};

  public:
    [[nodiscard]] auto bind_service() {
        return service_slot_.bind_service();
    }
    explicit Service(std::string u, bool c) : url(transfer::move(u)), cancel(c) {}
    std::string url;
    bool cancel, done = false, success = false;
    std::binary_semaphore attached{0}, completed{0};
    std::unique_ptr<h::Pool> pool;
    h::RequestId id{0};
    std::string body;
    bool attach(uv_loop_s* loop) noexcept {
        auto initialized = h::Pool::create(loop, 2, std::nullopt, h::ProxyPolicy::direct);
        if (!initialized)
            return false;
        pool.reset(initialized.pool.release());
        h::Request r{"POST",
                     url,
                     {{"X-Arbitrary", "one"}, {"X-Arbitrary", "two"}},
                     std::string("\0\xff\x80", 3)};
        auto result = pool->submit(transfer::move(r));
        if (!std::holds_alternative<h::RequestId>(result))
            return false;
        id.value = std::get<h::RequestId>(result).value;
        if (pool->next(id, h::ReceiverPin::callback([this](auto reply) noexcept {
                           resume(transfer::move(reply));
                       })) != h::NextAdmission::queued)
            return false;
        attached.release();
        return true;
    }
    void shutdown() noexcept {
        pool.reset();
    }
    void resume(h::Observation value) noexcept {
        if (auto* c = std::get_if<h::Chunk>(&value))
            body += c->bytes;
        if (std::holds_alternative<h::End>(value) || std::holds_alternative<h::Cancelled>(value) ||
            std::holds_alternative<h::Failure>(value)) {
            success = (cancel && std::holds_alternative<h::Cancelled>(value)) ||
                      (!cancel && std::holds_alternative<h::End>(value) &&
                       body == std::string("\0\xff\x80", 3));
            done = true;
            completed.release();
            return;
        }
        if (pool)
            check(pool->next(id, h::ReceiverPin::callback([this](auto reply) noexcept {
                                 resume(transfer::move(reply));
                             })) == h::NextAdmission::queued);
    }
};
int main(int argc, char** argv) {
    check(argc == 3);
    // The owner outlives all callbacks, including cancellation during shutdown.
    Service service(argv[1], std::string_view(argv[2]) == "shutdown");
    Port port;
    TraceSink trace;
    auto created = Resident::create(
        {2, 8, 1}, {port.bind_effects(), trace.bind_observer(), {}, service.bind_service()});
    check(std::holds_alternative<std::unique_ptr<Resident>>(created));
    auto* resident = std::get<std::unique_ptr<Resident>>(created).get();
    check(service.attached.try_acquire_for(std::chrono::seconds(4)));
    if (!service.cancel)
        check(service.completed.try_acquire_for(std::chrono::seconds(4)));
    auto drain = resident->stop_and_join();
    check(drain.clean && service.done && service.success);
    std::cout << "passed\n";
}
