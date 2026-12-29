#include "pal_native/resident.hpp"
#include "foreground.hpp"
#include "fixture_worker.hpp"
#include "pal_native/interop/uv/walk/handles.hpp"
#include "../../../src/detail/lane_credits.hpp"
#include <latch>
#include <array>
#include <chrono>
#include <cstdlib>
#include <source_location>

#include <cstdio>

#include <uv.h>

#if defined(__cpp_exceptions)
#error "exercise the actual exception-disabled resident"
#endif
using namespace pal::native_v1;
#define check(...) check_at((__VA_ARGS__), std::source_location::current())
void check_at(bool value, std::source_location where) {
    if (!value) {
        std::fputs(("resident noexception check " + std::to_string(where.line()) + "\n").c_str(),
                   stderr);
        std::abort();
    }
}
// One publication per callback. A read before publication observes only
// the explicit initial value, never the in-progress write.
template <class T> struct Receipt {
    const T before;
    T value{};
    detail::Notification done;
    explicit Receipt(T initial) : before(initial) {}
    void publish(T result) noexcept {
        check(!done.sent());
        value = result;
        done.notify();
    }
    T read() const noexcept {
        return done.sent() ? value : before;
    }
};
struct Count {
    detail::LaneCredits<256> events;
    void record() noexcept {
        check(events.acquire());
    }
    auto size() const noexcept {
        return events.used();
    }
};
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
struct LatePort final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, LatePort> effects_slot_{this};

  public:
    [[nodiscard]] auto bind_effects() {
        return effects_slot_.bind_effects();
    }
    std::optional<std::function<void(Terminal<Open>)>> duplicate;
    detail::Notification opened;
    Enqueue submit(Effect effect) noexcept {
        if (auto* open = std::get_if<Request<Open>>(&effect)) {
            duplicate.emplace(open->finish);
            open->finish(Fault{FaultKind::unavailable, Extent::not_applied, "offline"});
            opened.notify();
            return Enqueue::queued;
        }
        if (auto* close = std::get_if<Request<CloseTurn>>(&effect)) {
            close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, {}});
            return Enqueue::queued;
        }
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
    Count stopped_count;
    detail::Notification hold, entered;
    std::latch resume{1};
    void observe(Trace) noexcept {}
    void view_changed() noexcept {
        if (!hold.sent())
            return;
        hold.reset();
        entered.notify();
        resume.wait();
    }
    void stopped() noexcept {
        stopped_count.record();
    }
};
struct BadService final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::LoopService, BadService> service_slot_{this};

  public:
    [[nodiscard]] auto bind_service() {
        return service_slot_.bind_service();
    }
    bool attached = false, closed = false;
    bool attach(uv_loop_s*) noexcept {
        attached = true;
        return false;
    }
    void shutdown() noexcept {
        closed = true;
    }
};
template <class Predicate> void wait(Predicate ready) {
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!ready() && std::chrono::steady_clock::now() < end)
        uv_sleep(1);
    check(ready());
}
void check_user_transfer_capacity() {
    // Pause only the verifier observer at the exact FF-to-ready-queue handoff.
    struct TransferObserver final {
      private:
        ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, TransferObserver> observer_slot_{
            this};

      public:
        [[nodiscard]] auto bind_observer() {
            return observer_slot_.bind_observer();
        }
        detail::Notification entered;
        std::latch resume{1};
        void observe(Trace trace) noexcept {
            using Queued = TraceEvent<Mark::queued_user, std::monostate, std::string>;
            if (std::holds_alternative<Queued>(trace.observation) && entered.try_notify())
                resume.wait();
        }
        void stopped() noexcept {}
    } trace;
    Port port;
    auto created = Resident::create({2, 4, 1}, {port.bind_effects(), trace.bind_observer()});
    auto* resident = std::get<std::unique_ptr<Resident>>(created).get();
    check(resident->post(Barrier{"hold", true}) == Enqueue::queued);
    check(resident->post_registered_user("first", 1) == Enqueue::queued);
    wait([t = &trace] { return t->entered.sent(); });
    // Transport accepts owning admission commands even while the owner is
    // paused. Only the later owner receipt makes duplicate/full/queued facts.
    using Outcome = Receipt<Enqueue>;
    std::array<Outcome, 3> receipts{Outcome{Enqueue::invalid}, Outcome{Enqueue::invalid},
                                    Outcome{Enqueue::invalid}};
    auto offer = [resident, out = &receipts](std::size_t n, UserInput input) {
        return resident->post_user_async(
            transfer::move(input),
            ReceiptSink<UserAdmissionReceipt>{
                [target = &(*out)[n]](UserAdmissionReceipt receipt) noexcept {
                    target->publish(receipt.outcome);
                }});
    };
    check(offer(0, UserInput{"first", std::nullopt, "2"}) == AdmissionSubmission::queued);
    check(offer(1, UserInput{"second", std::nullopt, "3"}) == AdmissionSubmission::queued);
    check(offer(2, UserInput{"third", std::nullopt, "4"}) == AdmissionSubmission::queued);
    check(receipts[0].read() == Enqueue::invalid && receipts[1].read() == Enqueue::invalid &&
          receipts[2].read() == Enqueue::invalid);
    Receipt<Enqueue> timer_admitted{Enqueue::invalid};
    Receipt<bool> timer_cancelled{false};
    Count timer_terminal;
    check(resident->schedule_timer_async(
              TimerOffer{1, 60000,
                         ::pal::native_v1::ReceiptSink<TimerReceipt>{
                             [counter = &timer_terminal](TimerReceipt value) noexcept {
                                 check(value.identity == 1 &&
                                       value.disposition == TimerDisposition::cancelled);
                                 counter->record();
                             }}},
              ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerAdmissionReceipt>{
                  [out = &timer_admitted](TimerAdmissionReceipt receipt) noexcept {
                      out->publish(receipt.outcome);
                  }}) == AdmissionSubmission::queued);
    check(resident->cancel_timer_async(
              1, ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerCancellationReceipt>{
                     [out = &timer_cancelled](TimerCancellationReceipt receipt) noexcept {
                         out->publish(receipt.accepted);
                     }}) == AdmissionSubmission::queued);
    check(timer_admitted.read() == Enqueue::invalid && !timer_cancelled.read() &&
          timer_terminal.size() == 0);
    trace.resume.count_down();
    wait([t = &timer_terminal] { return t->size() == 1; });
    check(timer_admitted.read() == Enqueue::queued && timer_cancelled.read());
    wait([t = &receipts[2]] { return t->read() != Enqueue::invalid; });
    check(receipts[0].read() == Enqueue::duplicate && receipts[1].read() == Enqueue::queued &&
          receipts[2].read() == Enqueue::full);
    wait([resident] { return resident->snapshot().pending_users == 2; });
    check(resident->stop_and_join().clean);
}
void check_stop_during_view_publication() {
    struct ShutdownOrder final {
      private:
        ::pal::native_v1::ResidentSlot<::pal::native_v1::LoopService, ShutdownOrder> service_slot_{
            this};

      public:
        [[nodiscard]] auto bind_service() {
            return service_slot_.bind_service();
        }
        uv_loop_t* loop{};
        bool open_timer = false, stopped = false;
        bool attach(uv_loop_t* owner) noexcept {
            loop = owner;
            return true;
        }
        void shutdown() noexcept {
            stopped = true;
            pal::native_v1::interop::visit_handles(loop, [this](uv_handle_t* handle) noexcept {
                if (uv_handle_get_type(handle) == UV_TIMER && !uv_is_closing(handle))
                    open_timer = true;
            });
        }
    } service;
    Port port;
    TraceSink trace;
    auto created = Resident::create(
        {2, 4, 1}, {port.bind_effects(), trace.bind_observer(), {}, service.bind_service()});
    auto* resident = std::get<std::unique_ptr<Resident>>(created).get();
    trace.hold.notify();
    check(resident->post(SetServing{true}) == Enqueue::queued);
    wait([t = &trace] { return t->entered.sent(); });
    resident->request_stop();
    trace.resume.count_down();
    check(resident->stop_and_join().clean);
    check(service.stopped && !service.open_timer);
}
// A direct native effect port must obey the same ordered receipt contract
// as Portal, including a mismatching call ID after a real invocation.
void check_native_positions(bool wrong_id) {
    struct PositionPort final {
      private:
        ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, PositionPort> effects_slot_{
            this};

      public:
        [[nodiscard]] auto bind_effects() {
            return effects_slot_.bind_effects();
        }
        bool wrong;
        unsigned round = 0, invoked = 0, seals = 0, replies = 0;
        detail::Notification closed;
        std::optional<ExitKind> exit;
        explicit PositionPort(bool bad) : wrong(bad) {}
        Enqueue submit(Effect effect) noexcept {
            if (auto* open = std::get_if<Request<Open>>(&effect))
                open->finish(Point{Persistence::saved});
            else if (auto* preflight = std::get_if<Request<Preflight>>(&effect))
                preflight->finish(Preflight::Result{Prepared{}});
            else if (auto* generate = std::get_if<Request<Generate>>(&effect))
                generate->finish(Generate::Result{DraftRef{++round}});
            else if (auto* accept = std::get_if<Request<Accept>>(&effect)) {
                check(accept->input.draft.value == round);
                if (round < 3)
                    accept->finish(
                        Accept::Result{Batch{BatchRef{round}, {CallId{"a"}, CallId{"b"}}, {}}});
                else
                    accept->finish(Accept::Result{Answer{TextRef{1}}});
            } else if (auto* invoke = std::get_if<Request<Invoke>>(&effect)) {
                auto const* op = &invoke->input;
                check(op->batch.value == round && op->position.valid());
                check(op->position.index == invoked % 2 && op->position.count == 2 &&
                      op->position.sequence == invoked);
                check(op->id.value == (invoked % 2 ? "b" : "a"));
                ++invoked;
                invoke->finish(RecordedResult{CallId{wrong ? "other" : op->id.value}, true});
            } else if (auto* seal = std::get_if<Request<SealRound>>(&effect)) {
                if (round < 3)
                    check(std::get<BatchRef>(seal->input.round).value == round);
                else
                    check(std::holds_alternative<AnswerRound>(seal->input.round));
                ++seals;
                seal->finish(Point{Persistence::saved});
            } else if (auto* reply = std::get_if<Request<Reply>>(&effect)) {
                ++replies;
                reply->finish(Reply::Result{OutboxAccepted{"answer"}});
            } else if (auto* close = std::get_if<Request<CloseTurn>>(&effect)) {
                exit.emplace(close->input.kind);
                close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, {}});
                closed.notify();
            } else
                return Enqueue::closed;
            return Enqueue::queued;
        }
        void cancel_generation(Ticket) noexcept {}
    } port(wrong_id);
    TraceSink trace;
    auto created = Resident::create({2, 8, 1}, {port.bind_effects(), trace.bind_observer()});
    auto* resident = std::get<std::unique_ptr<Resident>>(created).get();
    check(resident->post(UserInput{"position", "hello", "binding"}) == Enqueue::queued);
    wait([p = &port] { return p->closed.sent(); });
    auto drain = resident->stop_and_join();
    check(port.exit == (wrong_id ? ExitKind::aborted : ExitKind::completed));
    if (wrong_id) {
        check(port.invoked == 1 && port.seals == 0 && port.replies == 0 && !drain.clean);
        check(drain.unresolved.size() == 1 && drain.unresolved[0].kind == FaultKind::schema &&
              drain.unresolved[0].extent == Extent::uncertain);
    } else
        check(port.invoked == 4 && port.seals == 3 && port.replies == 1 && drain.clean);
}
int main() {
    using namespace history;
    using BodyCode = HumanBodyCode;
    check(HumanBody{{HumanText{"hello"}, HumanText{"world"}}}.code() == BodyCode::ok);
    check(HumanBody{}.code() == BodyCode::invalid);
    check(HumanBody{{HumanText{""}}}.code() == BodyCode::invalid);
    check(HumanBody{{HumanText{std::string("a\0b", 3)}}}.code() == BodyCode::invalid);
    check(HumanBody{{HumanText{std::string(1, char(0xff))}}}.code() == BodyCode::invalid);
    check(HumanBody{{HumanText{std::string(human_text_limit + 1, 'x')}}}.code() ==
          BodyCode::invalid);
    check(HumanBody{{HumanInlineImage{"data:image/png;base64,YQ==", "image/png"}}}.code() ==
          BodyCode::ok);
    check(HumanBody{{HumanInlineImage{"data:image/png;base64,====", "image/png"}}}.code() ==
          BodyCode::invalid);
    check(HumanBody{{HumanInlineImage{"data:image/png;base64,YQ==", "image/jpeg"}}}.code() ==
          BodyCode::invalid);
    check(HumanBody{{HumanInlineImage{"file:///private/file", "image/png"}}}.code() ==
          BodyCode::invalid);
    check(
        HumanBody{{HumanArtifact{"fixture", "document", "fixture.txt", "not exposed", "ready", {}}}}
            .code() == BodyCode::requires_artifact_exposure);

    check_native_positions(false);
    check_native_positions(true);
    check_stop_during_view_publication();
    check_user_transfer_capacity();
    Port port;
    TraceSink trace;
    auto invalid = Resident::create({0, 2, 1}, {port.bind_effects(), trace.bind_observer()});
    check(std::get<ResidentCreateFailure>(invalid).code == ResidentCreateCode::invalid_limits);
    check(trace.stopped_count.size() == 0);
    BadService bad;
    auto refused = Resident::create(
        {2, 4, 1}, {port.bind_effects(), trace.bind_observer(), {}, bad.bind_service()});
    check(std::get<ResidentCreateFailure>(refused).code == ResidentCreateCode::service_attach);
    check(bad.attached && bad.closed && trace.stopped_count.size() == 1);
    auto created = Resident::create({2, 4, 1}, {port.bind_effects(), trace.bind_observer()});
    auto* owner = std::get_if<std::unique_ptr<Resident>>(&created);
    check(owner && bool(*owner));
    auto* resident = owner->get();
    auto view = resident->snapshot();
    check(view.admission(TurnKind::chat) == Admission::eligible);
    Count received;
    check(resident->schedule_timer({1, 0,
                                    ::pal::native_v1::ReceiptSink<TimerReceipt>{
                                        [c = &received](TimerReceipt receipt) noexcept {
                                            if (receipt.identity != 1 ||
                                                receipt.disposition != TimerDisposition::due)
                                                return ReceiptDelivery::refused;
                                            c->record();
                                            return ReceiptDelivery::delivered;
                                        }}}) == Enqueue::queued);
    wait([c = &received] { return c->size() == 1; });
    auto drained = resident->stop_and_join();
    check(drained.clean && trace.stopped_count.size() == 2);
    check(resident->stop_and_join().clean && trace.stopped_count.size() == 2);
    owner->reset();

    auto second = Resident::create({2, 4, 1}, {port.bind_effects(), trace.bind_observer()});
    auto* failing = std::get<std::unique_ptr<Resident>>(second).get();
    check(failing->post(ControlOffer{
              {1, ControlWorkKind::idle_operation},
              0,
              ::pal::native_v1::ReceiptSink<ControlClaimReceipt>{[](ControlClaimReceipt) noexcept {
                  return ReceiptDelivery::refused;
              }}}) == Enqueue::queued);
    wait([failing] { return failing->snapshot().other_work; });
    check(!failing->snapshot().control_hold);
    auto failure = failing->stop_and_join();
    check(!failure.clean && !failure.unresolved.empty());
    check(trace.stopped_count.size() == 3);
    // Keep the FF owner paused after an item. Owning submissions are
    // accepted without waiting, but their timer identities are admitted only
    // on owner reduction. After those exact receipts, close joins all timers.
    auto third = Resident::create({2, 16, 1}, {port.bind_effects(), trace.bind_observer()});
    auto* staged = std::get<std::unique_ptr<Resident>>(third).get();
    trace.hold.notify();
    check(staged->post(SetServing{true}) == Enqueue::queued);
    wait([t = &trace] { return t->entered.sent(); });
    std::array<Count, 16> receipts{};
    Count admissions, cancels;
    for (std::uint64_t id = 1; id <= receipts.size(); ++id) {
        check(staged->schedule_timer_async(
                  {id, 60000,
                   ::pal::native_v1::ReceiptSink<TimerReceipt>{[c = &receipts[id - 1],
                                                                id](TimerReceipt receipt) noexcept {
                       if (receipt.identity != id ||
                           receipt.disposition !=
                               (id % 2 ? TimerDisposition::cancelled : TimerDisposition::shutdown))
                           return ReceiptDelivery::refused;
                       c->record();
                       return ReceiptDelivery::delivered;
                   }}},
                  ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerAdmissionReceipt>{
                      [c = &admissions](TimerAdmissionReceipt receipt) noexcept {
                          check(receipt.outcome == Enqueue::queued);
                          c->record();
                      }}) == AdmissionSubmission::queued);
        if (id % 2)
            check(staged->cancel_timer_async(
                      id, ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerCancellationReceipt>{
                              [c = &cancels](TimerCancellationReceipt receipt) noexcept {
                                  check(receipt.accepted);
                                  c->record();
                              }}) == AdmissionSubmission::queued);
    }
    check(admissions.size() == 0 && cancels.size() == 0);
    trace.resume.count_down();
    wait([a = &admissions, c = &cancels, n = receipts.size()] {
        return a->size() == n && c->size() == n / 2;
    });
    staged->request_stop();
    check(staged->stop_and_join().clean);
    for (auto it = receipts.begin(); it != receipts.end(); ++it)
        check(it->size() == 1);
    check(trace.stopped_count.size() == 4);
    LatePort late;
    auto fourth = Resident::create({2, 8, 1}, {late.bind_effects(), trace.bind_observer()});
    auto lifetime = std::get<std::unique_ptr<Resident>>(transfer::move(fourth));
    check(lifetime->post(UserInput{"late", "hello", "binding"}) == Enqueue::queued);
    wait([p = &late] { return p->opened.sent(); });
    check(lifetime->stop_and_join().clean);
    lifetime.reset();
    // The original owning receipt route can be retained by a stale port,
    // but the actual resident address has expired. This is deliberately
    // after destruction, not just a stale ticket while State is alive.
    check(late.duplicate && bool(*late.duplicate));
    (*late.duplicate)(Fault{FaultKind::unavailable, Extent::not_applied, "late duplicate"});
    check(trace.stopped_count.size() == 5);
    // POSIX thread IDs may be recycled immediately after join. The unique
    // owner must remain destructible from another worker that reuses the ID.
    struct WorkerTrace final {
      private:
        ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, WorkerTrace> observer_slot_{
            this};

      public:
        [[nodiscard]] auto bind_observer() {
            return observer_slot_.bind_observer();
        }
        uv_thread_t thread{};
        void observe(Trace) noexcept {}
        void stopped() noexcept {
            thread = uv_thread_self();
        }
    } physical;
    for (unsigned attempt = 0; attempt != 16; ++attempt) {
        auto value = Resident::create({2, 4, 1}, {port.bind_effects(), physical.bind_observer()});
        auto resident_owner = std::get<std::unique_ptr<Resident>>(transfer::move(value));
        check(resident_owner->stop_and_join().clean);
        struct Reap {
            std::unique_ptr<Resident> owner;
            void operator()() noexcept {
                check(owner->stop_and_join().clean);
                owner.reset();
            }
        };
        fixture::Worker reaper(Reap{transfer::move(resident_owner)});
        reaper.join();
    }
    // Race startup grant and withdrawal. Only the process owner drives
    // the generated lifecycle; one owning FF task may win the credit.
    for (unsigned i = 0; i < 128; ++i) {
        ForegroundLoop foreground;
        std::latch start{1};
        bool granted = false;
        unsigned driven = 0;
        fixture::Worker producer([ready = &start, loop = &foreground, accepted = &granted,
                                  counter = &driven]() noexcept {
            ready->wait();
            *accepted =
                loop->grant(flux_foundry::task_wrapper_sbo{[counter]() noexcept { ++*counter; }});
        });
        fixture::Worker withdrawal([ready = &start, loop = &foreground]() noexcept {
            ready->wait();
            loop->withdraw();
        });
        start.count_down();
        check(foreground.drive());
        producer.join();
        withdrawal.join();
        check(driven == unsigned(granted));
        if (granted) {
            foreground.join();
            check(!foreground.drive());
        } else
            check(foreground.drive());
    }
    // Two external callers race for the same join permission; only one
    // pthread_join is allowed, and both see the immutable drain receipt.
    auto value = Resident::create({2, 4, 1}, {port.bind_effects(), trace.bind_observer()});
    auto* concurrent = std::get<std::unique_ptr<Resident>>(value).get();
    Count clean;
    auto join = [concurrent, c = &clean]() noexcept {
        if (concurrent->stop_and_join().clean)
            c->record();
    };
    fixture::Worker first(join);
    fixture::Worker second_join(join);
    first.join();
    second_join.join();
    check(clean.size() == 2 && trace.stopped_count.size() == 6);
}
