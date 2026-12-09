#include "../../../experiments/native_core/bootstrap/cache_reminder_owner.hpp"
#include <cstdlib>
#include <cstdio>
#include <map>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Cache reminder composition must compile without exceptions
#endif
namespace p = pal::native_v1;
namespace b = p::bootstrap;
namespace c = b::cache_notice;
namespace m = p::model;
#define REQUIRE(expr)                                                                                                                                          \
  do {                                                                                                                                                         \
    if(!(expr)) {                                                                                                                                              \
      std::fprintf(stderr, "failed: %s\n", #expr);                                                                                                             \
      std::abort();                                                                                                                                            \
    }                                                                                                                                                          \
  } while(false)

static p::channel::UserRoute route() { return {"endpoint", "fixture", "{}", "actor", "request"}; }
static c::Owner::Observation observation(m::cache_configuration::Mode mode = m::cache_configuration::Mode::reminder) {
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  c::Owner::Observation value;
  value.configuration.current.emplace();
  value.configuration.current->mode = mode;
  value.reminder.emplace();
  value.reminder->generation = 1;
  value.deadline.emplace(m::reminder::DeadlinePlan{{1, "resident", "binding", "epoch", "model"}, now, now + 10., 50000, mode});
  return value;
}
struct Harness {
  std::map<std::uint64_t, p::ReceiptSink<p::TimerReceipt>> timers;
  std::vector<std::string> diagnostics;
  std::function<void(std::optional<c::Owner::Observation>)> probe;
  std::uint64_t next = 1, refuse_at = 0;
  unsigned busy = 0, shows = 0;
  std::optional<b::CacheNoticeFallback> shown_reason;
  std::optional<b::CacheNoticeSubmission> show_result, withdrawal_result;
  c::Owner owner;
  Harness()
      : owner(
            [this](std::uint64_t, p::ReceiptSink<p::TimerReceipt> done) {
              if(next == refuse_at) return p::CacheTimerAdmission{p::Enqueue::full};
              auto id = next++;
              timers.emplace(id, std::move(done));
              return p::CacheTimerAdmission{p::Enqueue::queued, id};
            },
            [this](std::uint64_t id) {
              if(!timers.contains(id)) return false;
              complete(id, p::TimerDisposition::cancelled);
              return true;
            },
            [this](auto done) {
              if(busy) {
                --busy;
                return p::Enqueue::full;
              }
              REQUIRE(!probe);
              probe = std::move(done);
              return p::Enqueue::queued;
            },
            [this](p::channel::UserRoute, b::CacheNoticeProjection value, std::function<void(bool)> done) {
              ++shows;
              if(auto* card = std::get_if<b::CacheNoticeCard>(&value)) shown_reason = card->fallback;
              auto result = std::holds_alternative<b::CacheNoticeCard>(value) ? show_result : withdrawal_result;
              if(result) return *result;
              done(true);
              return b::CacheNoticeSubmission::accepted;
            },
            [this](std::string diagnostic) { diagnostics.push_back(std::move(diagnostic)); }) {}
  void complete(std::uint64_t id, p::TimerDisposition disposition) {
    auto found = timers.find(id);
    REQUIRE(found != timers.end());
    auto done = std::move(found->second);
    timers.erase(found);
    REQUIRE(done({id, disposition}) == p::ReceiptDelivery::delivered);
  }
  void observed(c::Owner::Observation value) {
    REQUIRE(bool(probe));
    auto done = std::exchange(probe, {});
    done(std::move(value));
  }
  void start() {
    owner.settled(route());
    owner.pump(true);
    REQUIRE(owner.observing());
  }
  void stop() {
    owner.stop();
    owner.pump(false);
    owner.pump(false);
    REQUIRE(owner.drained() && owner.clean() && timers.empty());
  }
};
int main() {
  {
    Harness h;
    h.start();
    h.owner.activity();
    h.observed(observation());
    h.owner.pump(true);
    REQUIRE(h.timers.empty() && !h.shows && !h.owner.observing());
    h.stop();
  }
  {
    Harness h;
    h.refuse_at = 2;
    h.start();
    h.observed(observation());
    h.owner.pump(true);
    REQUIRE(h.timers.empty() && !h.shows && h.diagnostics.size() == 1);
    h.stop(); // exact orphan cancellation must join
  }
  {
    Harness h;
    h.start();
    h.observed(observation());
    h.owner.pump(true);
    REQUIRE(h.timers.size() == 2);
    h.complete(2, p::TimerDisposition::due);
    h.owner.pump(true);
    REQUIRE(h.owner.observing());
    h.owner.activity(); // invalidate while fresh Model receipt is in flight
    h.observed(observation());
    h.owner.pump(true);
    h.owner.pump(true);
    REQUIRE(h.timers.empty() && !h.shows && !h.owner.observing());
    h.stop();
  }
  {
    Harness h;
    h.start();
    h.observed(observation(m::cache_configuration::Mode::keep_alive));
    h.owner.pump(true);
    REQUIRE(h.timers.empty() && !h.shows);
    h.stop();
  }
  {
    Harness h;
    auto fallback = [] {
      auto value = observation(m::cache_configuration::Mode::keep_alive);
      value.paid_deadline = m::keepalive::DeadlineRefusal::absent;
      return value;
    };
    h.start();
    h.observed(fallback());
    h.owner.pump(true);
    REQUIRE(h.timers.size() == 2);
    h.complete(2, p::TimerDisposition::due);
    h.owner.pump(true);
    h.observed(fallback());
    h.owner.pump(true);
    REQUIRE(h.shows == 1 && h.shown_reason == b::CacheNoticeFallback::no_eligible_keepalive_anchor);
    h.stop();
  }
  {
    Harness h;
    h.start();
    auto value = observation(m::cache_configuration::Mode::keep_alive);
    value.paid_deadline = m::keepalive::DeadlineRefusal::absent;
    h.observed(std::move(value));
    h.owner.pump(true);
    h.complete(2, p::TimerDisposition::due);
    h.owner.pump(true);
    auto pending = observation(m::cache_configuration::Mode::keep_alive);
    pending.paid_deadline = m::keepalive::DeadlineRefusal::no_action;
    h.observed(std::move(pending));
    h.owner.pump(true);
    h.owner.pump(true);
    REQUIRE(h.timers.empty() && !h.shows);
    h.stop();
  }
  {
    Harness h;
    h.start();
    auto value = observation(m::cache_configuration::Mode::keep_alive);
    value.paid_deadline = m::keepalive::DeadlineRefusal::unavailable;
    h.observed(std::move(value));
    h.owner.pump(true);
    REQUIRE(h.timers.empty() && !h.shows);
    h.stop();
  }
  {
    Harness h;
    h.show_result = b::CacheNoticeSubmission::unconfirmed;
    h.withdrawal_result = b::CacheNoticeSubmission::absent;
    h.start();
    h.observed(observation());
    h.owner.pump(true);
    h.complete(2, p::TimerDisposition::due);
    h.owner.pump(true);
    h.observed(observation());
    h.owner.pump(true);
    h.owner.pump(true);
    REQUIRE(h.shows == 2 && h.timers.empty() && !h.owner.clean());
    h.owner.stop();
    h.owner.pump(false);
    REQUIRE(h.owner.drained() && !h.owner.clean() && h.diagnostics.size() == 1);
  }
  {
    Harness h;
    h.start();
    h.observed(observation());
    h.owner.pump(true);
    REQUIRE(h.timers.size() == 2);
    m::cache_configuration::View previous, threshold;
    threshold.min_prefix_tokens = "40000";
    h.owner.changed(previous, threshold);
    h.owner.pump(true);
    REQUIRE(h.timers.size() == 2 && !h.owner.observing() && h.next == 3);
    auto keep = threshold;
    keep.mode = m::cache_configuration::Mode::keep_alive;
    h.owner.changed(threshold, keep);
    h.owner.pump(true);
    h.owner.pump(true);
    REQUIRE(h.timers.empty() && h.owner.observing());
    h.observed(observation(m::cache_configuration::Mode::keep_alive));
    h.owner.pump(true);
    REQUIRE(h.timers.empty());
    h.stop();
  }
  {
    Harness h;
    h.busy = 1;
    h.owner.settled(route());
    h.owner.pump(true);
    REQUIRE(!h.owner.observing());
    h.owner.pump(true);
    REQUIRE(h.owner.observing());
    h.observed(observation());
    h.owner.pump(true);
    REQUIRE(h.timers.size() == 2);
    h.stop();
  }
}
