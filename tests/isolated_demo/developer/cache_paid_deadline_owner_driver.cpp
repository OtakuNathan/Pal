#include "../../../experiments/native_core/bootstrap/cache_paid_deadline_owner.hpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Paid deadline composition must compile without exceptions
#endif
namespace p = pal::native_v1;
namespace c = p::bootstrap::cache_paid;
namespace m = p::model;
#define REQUIRE(expr)                                                                              \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "failed: %s\n", #expr);                                           \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
static c::Owner::Plan plan() {
    const double now =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    return {{{1, "pal:resident", "binding", "epoch", "endpoint"}, 2, 3, "turn"},
            m::keepalive::Decision::heartbeat,
            now - 1.,
            now + 20.,
            50000,
            0,
            0};
}
struct Harness {
    std::uint64_t next = 1;
    std::map<std::uint64_t, p::ReceiptSink<p::TimerReceipt>> timers;
    unsigned runs = 0, cancels = 0, refused = 0, busy = 0;
    bool reject_timer = false;
    c::Owner::Done done;
    c::Owner::CancelDone ack;
    std::vector<std::string> diagnostics;
    c::Owner owner;
    Harness()
        : owner(
              [this](std::uint64_t, p::ReceiptSink<p::TimerReceipt> done) {
                  if (reject_timer)
                      return p::CacheTimerAdmission{p::Enqueue::full};
                  auto id = next++;
                  timers.emplace(id, std::move(done));
                  return p::CacheTimerAdmission{p::Enqueue::queued, id};
              },
              [this](std::uint64_t id) {
                  timer(id, p::TimerDisposition::cancelled);
                  return true;
              },
              [this](m::PaidHeartbeat request, c::Owner::Done result) {
                  REQUIRE(request.key.turn == "turn" && request.key.account == 2 &&
                          request.key.carrier == 3);
                  if (refused) {
                      --refused;
                      return p::Enqueue::full;
                  }
                  REQUIRE(!done);
                  ++runs;
                  done = std::move(result);
                  return p::Enqueue::queued;
              },
              [this](m::PaidHeartbeatCancel request, c::Owner::CancelDone result) {
                  REQUIRE(request.key.turn == "turn" && request.key.account == 2 &&
                          request.key.carrier == 3);
                  if (busy) {
                      --busy;
                      return p::Enqueue::full;
                  }
                  REQUIRE(!ack);
                  ++cancels;
                  ack = std::move(result);
                  return p::Enqueue::queued;
              },
              [this](std::string message) { diagnostics.push_back(std::move(message)); }) {}
    void timer(std::uint64_t id, p::TimerDisposition disposition = p::TimerDisposition::due) {
        auto found = timers.find(id);
        REQUIRE(found != timers.end());
        auto receive = std::move(found->second);
        timers.erase(found);
        REQUIRE(receive({id, disposition}) == p::ReceiptDelivery::delivered);
    }
    void result(std::optional<c::Owner::Receipt> receipt) {
        REQUIRE(bool(done));
        std::exchange(done, {})(std::move(receipt));
    }
    void cancel_ack(bool accepted) {
        REQUIRE(bool(ack));
        std::exchange(ack, {})(m::PaidHeartbeatCancelReceipt{accepted});
    }
    void start() {
        REQUIRE(owner.open(plan()));
        timer(1);
        owner.pump(true);
        REQUIRE(runs == 1 && owner.observing());
    }
};
int main() {
    {
        Harness h;
        h.start();
        REQUIRE(!h.owner.open(plan()));
        m::PaidHeartbeatReceipt receipt;
        receipt.code = m::PaidHeartbeatCode::renewed;
        h.result(std::move(receipt));
        h.owner.pump(true);
        auto joined = h.owner.take_joined();
        REQUIRE(joined && joined->outcome &&
                joined->outcome->code == m::PaidHeartbeatCode::renewed && !joined->retired &&
                joined->action_admitted);
        REQUIRE(!h.owner.busy() && h.owner.clean() && h.runs == 1);
    }
    {
        Harness h;
        REQUIRE(h.owner.open(plan()));
        h.timer(1);
        h.owner.pump(true, true); // pending input wins even on a due receipt
        auto joined = h.owner.take_joined();
        REQUIRE(joined && joined->retired && !joined->action_admitted && !h.runs);
    }
    {
        Harness h;
        h.start();
        h.busy = 1;
        h.owner.pump(false, true);
        REQUIRE(h.owner.observing() && !h.cancels);
        h.owner.pump(false);
        REQUIRE(h.cancels == 1 && !h.owner.take_joined());
        h.cancel_ack(true);
        h.owner.pump(false);
        REQUIRE(h.owner.observing() && !h.owner.take_joined());
        m::PaidHeartbeatReceipt stopped;
        stopped.code = m::PaidHeartbeatCode::stopped;
        h.result(std::move(stopped));
        h.owner.pump(false);
        auto joined = h.owner.take_joined();
        REQUIRE(joined && joined->retired && joined->outcome && h.owner.clean());
    }
    {
        Harness h;
        h.start();
        h.owner.retire();
        h.owner.pump(false);
        h.result(m::PaidHeartbeatReceipt{});
        h.owner.pump(false);
        REQUIRE(h.owner.observing() && !h.owner.take_joined());
        h.cancel_ack(false);
        h.owner.pump(false);
        REQUIRE(h.owner.take_joined() && h.owner.clean());
    }
    {
        Harness h;
        h.refused = 1;
        REQUIRE(h.owner.open(plan()));
        h.timer(1);
        h.owner.pump(true);
        REQUIRE(h.timers.size() == 1 && !h.runs && !h.owner.observing());
        h.owner.retire();
        h.owner.pump(false);
        REQUIRE(!h.owner.take_joined());
        h.owner.pump(false);
        REQUIRE(h.owner.take_joined() && h.timers.empty());
    }
    {
        Harness h;
        h.start();
        h.result({});
        h.owner.pump(true);
        auto joined = h.owner.take_joined();
        REQUIRE(joined && joined->action_admitted && !joined->outcome && !h.owner.clean() &&
                h.runs == 1);
    }
    {
        Harness h;
        h.reject_timer = true;
        REQUIRE(!h.owner.open(plan()));
        REQUIRE(h.owner.take_joined() && h.owner.clean() && !h.owner.busy());
    }
}
