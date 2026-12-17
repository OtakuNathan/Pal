#pragma once

#include "pal_native/http.hpp"
#include "pal_native/websocket.hpp"
#include "effect_values.hpp"
#include "notice_values.hpp"
#include <memory>
#include <string>

namespace pal::native_v1 {
class ForegroundLoop;
}
namespace pal::native_v1::live {

// Owner-loop transport, not a second scheduler. All methods are called by the
// one business owner; the FF reducer and its EffectPort/Observer callbacks run
// on the native loop. The read-only wake descriptor remains owned by this
// session. Drain the mailbox on readiness; do not read or close it separately.
// Every effect has an independent attempt identity, also for a close retry
// using the same resident ticket. A stale/duplicate completion returns false.
class LiveSession final {
  public:
    LiveSession(unsigned queued_users, unsigned queued_events);
    LiveSession(unsigned queued_users, unsigned queued_events, bool owner_work);
    LiveSession(unsigned queued_users, unsigned queued_events, bool owner_work,
                bool persistence_required);
    LiveSession(unsigned, unsigned, bool, bool, std::shared_ptr<ForegroundLoop>);
    ~LiveSession();
    LiveSession(LiveSession const&) = delete;
    LiveSession& operator=(LiveSession const&) = delete;

    void abandon_owner();
    int wake_fd() const;
    std::string post_user(std::string const& message_id, std::string const& text,
                          std::string const& binding);
    std::string post_user_reference(std::string const& message_id, std::string const& reference);
    std::string post_registered_body(std::string const& reference, history::RegisteredBody body);
    std::string post_user_reference_async(std::string const& message_id,
                                          std::string const& reference);
    std::string post_registered_body_async(std::string const& reference,
                                           history::RegisteredBody body);
    std::string offer_background(std::string const& turn, std::string const& reference);
    std::string interrupt(std::string const& turn, std::string const& kind,
                          std::string const& generation);
    std::string barrier(std::string const& name, bool enabled);
    std::string set_serving(bool enabled);
    // Decimal uint64 identities/delays preserve the full integer domain.
    // A queued timer reserves its only terminal notice until the owner
    // consumes or withdraws that exposed callback (ack_timer).
    std::string schedule_timer(std::string const& reference, std::string const& delay_ms);
    bool cancel_timer(std::string const& reference);
    bool ack_timer(std::string const& reference);
    bool notify_sources();
    std::string post_owner_event(std::string const& reference, std::string const& kind);
    bool complete_owner_work(std::string const& attempt, std::string const& terminal_json);
    bool complete_owner_value(std::string const& attempt, OwnerReceiptValue value);
    std::string claim_control(std::string const& reference, std::string const& kind,
                              std::string const& origin_attempt);
    std::string release_control(std::string const& reference, std::string const& kind);
    bool withdraw_control_claim(std::string const& reference);
    std::string release_reset(std::string const& reference, bool committed);
    std::uint64_t admission_revision() const noexcept;
    ControlFacts control_facts() const noexcept;
    bool control_probe(ControlProbe) const noexcept;
    ActiveOwnerValue active_owner() const;
    bool control_matches(std::string const& reference, std::string const& kind) const noexcept;
    View snapshot_value() const;
    std::string snapshot_json() const;
    std::string drain_json();
    NoticeBatchValue drain_values();
    bool complete(std::string const& attempt, std::string const& terminal_json);
    bool complete_effect_value(std::string const& attempt, EffectReceiptValue value);

    // Transitional provider-neutral HTTP observations for compatibility
    // workers. next/close may wait; callers must not hold the interpreter lock.
    bool http_enabled() const noexcept;
    bool transport_values_enabled() const noexcept;
    std::string http_submit_value(std::string const& pool, http::Request request);
    http::Observation http_next_value(std::string const& request);
    std::string ws_stage_value(ws::Connect config);
    ws::Result ws_perform_value(std::string const& id, ws::Action action);
    std::string http_open_pool(bool direct, std::string const& ca);
    std::string http_submit(std::string const& pool, std::string const& request);
    std::string http_next(std::string const& request);
    bool http_cancel(std::string const& request);
    bool http_close(std::string const& request);
    bool http_retire(std::string const& pool);
    std::string ws_stage(std::string const& config);
    std::string ws_perform(std::string const& id, std::string const& operation);
    bool ws_cancel(std::string const& id);
    bool ws_close(std::string const& id);

    // Nonblocking stop; keep draining and settling effects, including close,
    // until the stopped notice. join_json is then safe on the owner loop.
    void request_stop();
    std::string join_json();

  private:
    class State;
    std::unique_ptr<State> state_;
};

} // namespace pal::native_v1::live
