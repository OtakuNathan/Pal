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
#define REQUIRE(expr)                                                                              \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "failed: %s\n", #expr);                                           \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)

static p::channel::UserRoute route() {
    return {"endpoint", "fixture", "{}", "actor", "request"};
}
static c::Owner::Observation
observation(m::cache_configuration::Mode mode = m::cache_configuration::Mode::reminder) {
    const double now =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    c::Owner::Observation value;
    value.configuration.current.emplace();
    value.configuration.current->mode = mode;
    value.reminder.emplace();
    value.reminder->generation = 1;
    value.deadline.emplace(m::reminder::DeadlinePlan{
        {1, "resident", "binding", "epoch", "model"}, now, now + 10., 50000, mode});
    return value;
}
struct Harness {
    std::map<std::uint64_t, p::ReceiptSink<p::TimerReceipt>> timers;
    std::vector<std::string> diagnostics;
    std::function<void(std::optional<c::Owner::Observation>)> probe;
    std::uint64_t next = 1, refuse_at = 0;
    unsigned busy = 0, shows = 0, paid_runs = 0;
    b::cache_paid::Owner::Done paid_done;
    b::cache_paid::Owner::HotDone hot_done;
    std::function<void(bool)> hot_published;
    unsigned hot_cancels = 0;
    b::DialogueHotCancel hot_cancel_result = b::DialogueHotCancel::too_late;
    std::optional<b::CacheHotResult> hot_result;
    std::optional<std::uint64_t> shown_remaining;
    std::optional<b::CacheNoticeFallback> shown_reason;
    std::optional<b::CacheNoticeSubmission> show_result, withdrawal_result;
    c::Owner owner;
    Harness()
        : owner(
              [this](std::uint64_t, p::ReceiptSink<p::TimerReceipt> done) {
                  if (next == refuse_at)
                      return p::CacheTimerAdmission{p::Enqueue::full};
                  auto id = next++;
                  timers.emplace(id, std::move(done));
                  return p::CacheTimerAdmission{p::Enqueue::queued, id};
              },
              [this](std::uint64_t id) {
                  if (!timers.contains(id))
                      return false;
                  complete(id, p::TimerDisposition::cancelled);
                  return true;
              },
              [this](auto done) {
                  if (busy) {
                      --busy;
                      return p::Enqueue::full;
                  }
                  REQUIRE(!probe);
                  probe = std::move(done);
                  return p::Enqueue::queued;
              },
              [this](p::channel::UserRoute, b::CacheNoticeProjection value,
                     std::function<void(bool)> done) {
                  ++shows;
                  if (auto* card = std::get_if<b::CacheNoticeCard>(&value)) {
                      shown_reason = card->fallback;
                      shown_remaining = card->remaining_seconds;
                  }
                  auto result = std::holds_alternative<b::CacheNoticeCard>(value)
                                    ? show_result
                                    : withdrawal_result;
                  if (result)
                      return *result;
                  done(true);
                  return b::CacheNoticeSubmission::accepted;
              },
              [this](std::string diagnostic) { diagnostics.push_back(std::move(diagnostic)); },
              [this](m::PaidHeartbeat input, b::cache_paid::Owner::Done done) {
                  REQUIRE(input.key.turn == "turn" && input.key.account == 2 && !paid_done);
                  ++paid_runs;
                  paid_done = std::move(done);
                  return p::Enqueue::queued;
              },
              [](m::PaidHeartbeatCancel, b::cache_paid::Owner::CancelDone done) {
                  done(m::PaidHeartbeatCancelReceipt{true});
                  return p::Enqueue::queued;
              },
              [this](m::budget::PaidHotCompact input, b::cache_paid::Owner::HotDone done) {
                  REQUIRE(input.key.turn == "turn" && input.key.account == 2 && !hot_done);
                  hot_done = std::move(done);
                  return p::Enqueue::queued;
              },
              [this](m::budget::PaidHotCompact input) {
                  REQUIRE(input.key.turn == "turn" && input.key.account == 2);
                  ++hot_cancels;
                  return hot_cancel_result;
              },
              [this](p::channel::UserRoute saved, b::CacheHotResult result,
                     std::optional<b::CompactProposalDraft> proposal,
                     std::function<void(bool)> done) {
                  REQUIRE(saved == route() && !hot_published && !hot_result && !proposal);
                  hot_result = std::move(result);
                  hot_published = std::move(done);
                  return b::CacheNoticeSubmission::accepted;
              }) {}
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
        owner.settled(route(), "turn", true);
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
static c::Owner::Observation paid_observation() {
    auto value = observation(m::cache_configuration::Mode::keep_alive);
    auto& estimate = std::get<m::reminder::DeadlinePlan>(*value.deadline);
    value.paid_deadline = m::keepalive::DeadlinePlan{{estimate.key, 2, 3, "turn"},
                                                     m::keepalive::Decision::heartbeat,
                                                     estimate.notice_at - 0.1,
                                                     estimate.notice_at + 4.,
                                                     50000,
                                                     0,
                                                     0};
    return value;
}
static c::Owner::Observation stopped_observation() {
    auto value = observation(m::cache_configuration::Mode::keep_alive);
    value.paid_deadline = m::keepalive::DeadlineRefusal::absent;
    return value;
}
static m::PaidHeartbeatReceipt stopped(std::string reason) {
    m::PaidHeartbeatReceipt value;
    value.code = m::PaidHeartbeatCode::stopped;
    value.extent = m::Extent::submitted;
    value.account.id = 2;
    value.account.attempts = 1;
    value.account.release_carrier = true;
    value.account.stopped = std::move(reason);
    value.accounted = true;
    value.accounting = m::usage::Code::ok;
    return value;
}
int main() {
    for (auto reason : {b::CacheNoticeFallback::renewal_not_confirmed,
                        b::CacheNoticeFallback::reasoning_removed}) {
        Harness h;
        h.start();
        h.observed(paid_observation());
        h.owner.pump(true);
        REQUIRE(h.timers.size() == 1);
        h.complete(1, p::TimerDisposition::due);
        h.owner.pump(true);
        REQUIRE(h.paid_runs == 1 && h.paid_done);
        std::exchange(h.paid_done, {})(stopped(reason == b::CacheNoticeFallback::reasoning_removed
                                                   ? "reasoning_removed"
                                                   : "renewal_not_confirmed"));
        h.owner.pump(true);
        REQUIRE(bool(h.probe));
        h.observed(stopped_observation());
        h.owner.pump(true);
        REQUIRE(h.timers.size() == 2);
        h.complete(3, p::TimerDisposition::due);
        h.owner.pump(true);
        h.observed(stopped_observation());
        h.owner.pump(true);
        REQUIRE(h.shows == 1 && h.shown_reason == reason && h.shown_remaining &&
                *h.shown_remaining <= 4 && h.paid_runs == 1);
        h.stop();
    }
    for (bool changed_epoch : {false, true}) {
        Harness h;
        h.start();
        h.observed(paid_observation());
        h.owner.pump(true);
        h.complete(1, p::TimerDisposition::due);
        h.owner.pump(true);
        std::exchange(h.paid_done, {})(stopped("renewal_not_confirmed"));
        h.owner.pump(true);
        auto next = changed_epoch ? stopped_observation() : paid_observation();
        if (changed_epoch)
            std::get<m::reminder::DeadlinePlan>(*next.deadline).key.epoch = "other";
        h.observed(std::move(next));
        h.owner.pump(true);
        REQUIRE(h.timers.empty() && !h.shows && h.paid_runs == 1);
        h.stop();
    }
    {
        Harness h;
        h.start();
        h.observed(paid_observation());
        h.owner.pump(true);
        h.complete(1, p::TimerDisposition::due);
        h.owner.pump(true);
        h.owner.activity();
        std::exchange(h.paid_done, {})(stopped("renewal_not_confirmed"));
        h.owner.pump(true);
        REQUIRE(h.timers.empty() && !h.shows && !h.probe && h.paid_runs == 1);
        h.stop();
    }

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
        REQUIRE(h.shows == 1 &&
                h.shown_reason == b::CacheNoticeFallback::no_eligible_keepalive_anchor);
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
    {
        Harness h;
        h.start();
        auto value = paid_observation();
        std::get<m::keepalive::DeadlinePlan>(*value.paid_deadline).action =
            m::keepalive::Decision::compact;
        h.observed(std::move(value));
        h.owner.pump(true);
        h.complete(1, p::TimerDisposition::due);
        h.owner.pump(true);
        REQUIRE(h.hot_done && h.owner.observing() && !h.paid_runs);
        h.owner.activity();
        h.owner.pump(false, true);
        REQUIRE(h.hot_cancels == 1 && !h.hot_result);
        std::exchange(h.hot_done, {})(
            b::cache_paid::Owner::HotReceipt{b::CacheHotOutcome::compacted, false, true, {}});
        h.owner.pump(false);
        REQUIRE(h.hot_result && h.hot_result->outcome == b::CacheHotOutcome::compacted &&
                h.owner.observing() && h.hot_published);
        h.owner.stop();
        h.owner.pump(false);
        REQUIRE(!h.owner.drained());
        std::exchange(h.hot_published, {})(true);
        h.owner.pump(false);
        REQUIRE(h.owner.drained() && h.owner.clean());
    }
    {
        Harness h;
        h.hot_cancel_result = b::DialogueHotCancel::accepted;
        h.start();
        auto value = paid_observation();
        std::get<m::keepalive::DeadlinePlan>(*value.paid_deadline).action =
            m::keepalive::Decision::compact;
        h.observed(std::move(value));
        h.owner.pump(true);
        h.complete(1, p::TimerDisposition::due);
        h.owner.pump(true);
        REQUIRE(h.hot_done);
        h.owner.pump(false, true);
        REQUIRE(h.hot_cancels == 1 && h.owner.observing());
        std::exchange(h.hot_done, {})(
            b::cache_paid::Owner::HotReceipt{b::CacheHotOutcome::unavailable, true, true, {}});
        h.owner.pump(false);
        REQUIRE(!h.hot_result && !h.owner.observing());
        h.stop();
    }
    {
        Harness h;
        h.owner.settled(route(), "turn", false);
        h.owner.pump(true);
        auto value = paid_observation();
        std::get<m::keepalive::DeadlinePlan>(*value.paid_deadline).action =
            m::keepalive::Decision::compact;
        h.observed(std::move(value));
        h.owner.pump(true);
        REQUIRE(h.timers.empty() && !h.hot_done && !h.hot_result && h.diagnostics.size() == 1);
        h.stop();
    }
}
