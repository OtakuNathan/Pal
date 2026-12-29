#if defined(PAL_NATIVE_REQUIRE_WEBSOCKET_NOEXCEPT) && defined(__cpp_exceptions)
#error "WebSocket transport must compile with exceptions disabled"
#endif
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include "websocket_bridge.hpp"
#define SM_DEF "websocket_bridge_operation.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "websocket_bridge_entry.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "transport_bridge_phase.inc"
#include "jacquard/machine.hpp"
#include "bridge_machine.hpp"
#include <uv.h>
#include "bridge_ingress.hpp"
#include <map>
#include <new>

namespace pal::native_v1::ws {
namespace {
Failure unavailable(http::FailureKind kind) noexcept {
    return {kind, Extent::not_connected};
}
Failure unavailable() noexcept {
    return unavailable(http::FailureKind::closed);
}
}
using transport_detail::BridgeMachine;
struct BridgeOperation final : BridgeMachine<BridgeOperation, jacquard::WebSocketBridgeOperation> {
};
struct BridgeEntry final : BridgeMachine<BridgeEntry, jacquard::WebSocketBridgeEntry> {};
struct BridgePhase final : BridgeMachine<BridgePhase, jacquard::TransportBridgePhase> {};
static_assert(BridgeOperation::validate_rulebook());
static_assert(BridgeEntry::validate_rulebook());
static_assert(BridgePhase::validate_rulebook());

struct Bridge::State : transport_detail::OwnerIngress<BridgePhase::State> {
    using OpState = BridgeOperation::State;
    using OpEvent = BridgeOperation::Event;
    using EntryState = BridgeEntry::State;
    using EntryEvent = BridgeEntry::Event;
    using Phase = BridgePhase::State;
    using Event = BridgePhase::Event;
    struct Entry final : Receiver {
        // The single owner registry retains this entry through the exact
        // lower operation join. The receiver holds only the one-shot credit.
        uv_async_t* wake; // remains open until every operation joins
        bool lower_credit = false;
        BridgeOperation operation;
        BridgeEntry lifecycle;
        std::optional<Connect> config;
        std::unique_ptr<Connection> socket;
        std::optional<Action> action;
        std::optional<Result> result;
        std::optional<Ticket> operation_receipt;
        std::vector<Ticket> close_receipts;
        Entry(uv_async_t* w, Connect c) : wake(w), config(transfer::move(c)) {}
        ~Entry() {
            if (lower_credit || operation.state() == OpState::Lower)
                std::terminate();
        }
        void retain() noexcept {
            if (lower_credit || operation.state() != OpState::Queued)
                std::terminate();
            lower_credit = true;
        }
        void release() noexcept {
            if (!lower_credit || operation.state() == OpState::Lower)
                std::terminate();
            lower_credit = false;
        }
        void cancelled() noexcept {
            lifecycle.advance<EntryEvent::Cancel>();
        }
        void complete_queued(Result value) noexcept {
            if (operation.state() != OpState::Queued || result)
                std::terminate();
            action.reset();
            result.emplace(transfer::move(value));
            operation.advance<OpEvent::CompleteQueued>();
        }
        void resume(Result value) noexcept {
            if (!lower_credit || operation.state() != OpState::Lower || action || result)
                std::terminate();
            result.emplace(transfer::move(value));
            operation.advance<OpEvent::CompleteLower>();
            if (uv_async_send(wake))
                std::terminate();
        }
    };
    const std::size_t capacity;
    // The closed identity index is immutable after publish. Its atomic
    // claim represents the compatibility close ownership transfer.
    struct Closed {
        detail::Notification claimed;
    };
    std::map<std::uint64_t, std::unique_ptr<Closed>> closed_ids;
    std::map<std::uint64_t, std::unique_ptr<Entry>> entries;
    std::uint64_t next_id = 1;
    uv_loop_t* loop = nullptr; // libuv owner ABI, valid until wake close joins
    uv_async_t wake{};
    BridgePhase phase;
    std::optional<Pin> wake_anchor;
    explicit State(std::size_t n) : OwnerIngress(n), capacity(n) {}
    ~State() {
        if (phase.state() != Phase::Fresh && phase.state() != Phase::Joined)
            std::terminate();
    }
    void publish_phase() noexcept {
        publish(phase.state());
    }
    void signal() noexcept {
        if ((phase.state() == Phase::Open || phase.state() == Phase::Closing) &&
            !finalized.sent() && uv_async_send(&wake))
            std::terminate();
    }
    bool closed_exists(ConnectionId id) noexcept {
        auto it = closed_ids.find(id.value);
        return it != closed_ids.end() && !it->second->claimed.sent();
    }
    bool closed_close(ConnectionId id) noexcept {
        auto it = closed_ids.find(id.value);
        if (it != closed_ids.end())
            it->second->claimed.notify();
        return true;
    }
    void complete_waiters() noexcept {
        for (auto it = entries.begin(); it != entries.end();) {
            auto* e = it->second.get();
            if (e->operation.state() == OpState::Ready) {
                if (!e->result || !e->operation_receipt)
                    std::terminate();
                auto result = *std::exchange(e->result, {});
                e->operation.advance<OpEvent::Take>();
                auto reply = *e->operation_receipt;
                e->operation_receipt.reset();
                deliver(reply, transfer::move(result));
            }
            if (e->lifecycle.state() == EntryState::Detached &&
                e->operation.state() == OpState::Idle && !e->close_receipts.empty()) {
                for (auto reply : e->close_receipts)
                    deliver(reply, true);
                entries.erase(it++);
            } else
                ++it;
        }
    }
    void finalize_if_settled() noexcept {
        if (phase.state() != Phase::Closing || finalized.sent())
            return;
        complete_waiters();
        for (auto pos = entries.begin(); pos != entries.end(); ++pos) {
            auto* e = pos->second.get();
            if (e->lifecycle.state() != EntryState::Detached ||
                e->operation.state() != OpState::Idle)
                return;
        }
        for (auto it = entries.begin(); it != entries.end(); ++it)
            closed_ids.emplace(it->first, std::make_unique<Closed>());
        entries.clear();
        finish();
        executor->close();
        uv_close(interop::uv_handle(&wake), State::wake_closed);
    }
    void detach(Entry* e) noexcept {
        if (e->lifecycle.state() == EntryState::Detached)
            return;
        if (e->lifecycle.state() != EntryState::CancelRequested)
            std::terminate();
        if (e->socket) {
            e->socket->shutdown();
            e->socket.reset();
        }
        e->config.reset();
        if (e->operation.state() == OpState::Queued)
            e->complete_queued(Cancelled{});
        else if (e->action)
            std::terminate();
        e->lifecycle.advance<EntryEvent::Detach>();
    }
    void process() noexcept {
        if (finalized.sent())
            return;
        complete_waiters();
        if (phase.state() == Phase::Closing) {
            finalize_if_settled();
            return;
        }
        if (phase.state() != Phase::Open)
            return;
        for (auto pos = entries.begin(); pos != entries.end(); ++pos) {
            auto* e = pos->second.get();
            if (e->lifecycle.state() != EntryState::Open) {
                detach(e);
                continue;
            }
            if (e->operation.state() != OpState::Queued)
                continue;
            if (!e->action || e->result)
                std::terminate();
            auto action = *std::exchange(e->action, {});
            if (!e->socket) {
                if (std::holds_alternative<Probe>(action)) {
                    e->complete_queued(Available{false});
                    continue;
                }
                if (!std::holds_alternative<Open>(action) || !e->config) {
                    e->complete_queued(unavailable());
                    continue;
                }
                auto created = Connection::create(loop, *std::exchange(e->config, {}));
                if (auto* refused = std::get_if<InitFailure>(&created)) {
                    e->complete_queued(Failure{http::FailureKind::unavailable,
                                               Extent::not_connected, refused->system});
                    continue;
                }
                e->socket.reset(std::get<std::unique_ptr<Connection>>(created).release());
            }
            auto status =
                e->socket->submit(transfer::move(action), ReceiverPin::retain_intrusive(e));
            if (status == Admission::queued)
                e->operation.advance<OpEvent::Borrow>();
            else {
                e->complete_queued(unavailable(http::FailureKind::internal));
            }
        }
        complete_waiters();
    }
    static void wake_closed(uv_handle_t* h) noexcept {
        auto* s = static_cast<State*>(h->data);
        auto owner = std::exchange(s->wake_anchor, std::nullopt);
        if (!owner)
            std::terminate(); // each attached wake handle pins the bridge once
        (*owner)->phase.advance<Event::Closed>();
        (*owner)->loop = nullptr;
        (*owner)->publish_phase();
    }
    std::optional<ConnectionId> stage(Connect config) noexcept {
        if (phase.state() != Phase::Open || entries.size() >= capacity || !next_id)
            return {};
        auto entry = storage::try_owner<Entry>(&wake, transfer::move(config));
        if (!entry)
            return {};
        auto id = next_id;
        if (!entries.emplace(id, transfer::move(entry)).second)
            return {};
        ++next_id;
        return ConnectionId{id};
    }
    void perform(ConnectionId id, Action action, Ticket reply) noexcept {
        if (finalized.sent()) {
            deliver(reply, closed_exists(id) ? Result(Cancelled{}) : Result(unavailable()));
            return;
        }
        auto it = entries.find(id.value);
        if (it == entries.end() || it->second->operation.state() != OpState::Idle) {
            deliver(reply, Result(unavailable()));
            return;
        }
        auto* e = it->second.get();
        if (e->lifecycle.state() != EntryState::Open || phase.state() != Phase::Open) {
            deliver(reply, Result(Cancelled{}));
            return;
        }
        e->action.emplace(transfer::move(action));
        e->operation_receipt.emplace(reply);
        e->operation.advance<OpEvent::Queue>();
        signal();
    }
    bool cancel(ConnectionId id) noexcept {
        if (finalized.sent())
            return closed_exists(id);
        auto it = entries.find(id.value);
        if (it == entries.end())
            return false;
        it->second->cancelled();
        signal();
        return true;
    }
    void close(ConnectionId id, Ticket reply) noexcept {
        if (finalized.sent()) {
            deliver(reply, closed_close(id));
            return;
        }
        auto it = entries.find(id.value);
        if (it == entries.end()) {
            deliver(reply, true);
            return;
        }
        it->second->cancelled();
        it->second->close_receipts.push_back(reply);
        complete_waiters();
        signal();
    }
};
Bridge::Bridge(std::size_t capacity) : state_(storage::try_owner<State>(capacity)) {}
Bridge::~Bridge() {
    if (state_ && state_->status() == State::Phase::Open)
        std::terminate();
}
bool Bridge::attach(uv_loop_s* loop) noexcept {
    if (!state_ || !loop)
        return false;
    auto s = state_;
    if (s->phase.state() != State::Phase::Fresh)
        return false;
    s->loop = loop;
    s->thread.emplace();
    if (!s->capacity || !s->replies || s->ready_read < 0 ||
        uv_async_init(
            loop, &s->wake,
            [](uv_async_t* h) noexcept { static_cast<State*>(h->data)->process(); })) {
        s->phase.advance<State::Event::Refuse>();
        s->loop = nullptr;
        s->finish();
        s->publish_phase();
        return false;
    }
    uv_handle_set_data(interop::uv_handle(&s->wake), state_.get());
    s->wake_anchor.emplace(state_);
    s->executor.emplace(std::nothrow, loop, 4096, 32);
    if (s->executor->error()) {
        s->phase.advance<State::Event::Attach>();
        s->phase.advance<State::Event::Stop>();
        s->finish();
        s->publish_phase();
        uv_close(interop::uv_handle(&s->wake), State::wake_closed);
        return false;
    }
    s->phase.advance<State::Event::Attach>();
    s->publish_phase();
    return true;
}
void Bridge::shutdown() noexcept {
    if (!state_)
        return;
    auto s = state_;
    auto previous = s->phase.state();
    if (previous == State::Phase::Closing || previous == State::Phase::Joined)
        return;
    s->phase.advance<State::Event::Stop>();
    if (previous == State::Phase::Fresh) {
        s->finish();
        s->publish_phase();
        return;
    }
    s->publish_phase();
    for (auto pos = s->entries.begin(); pos != s->entries.end(); ++pos) {
        auto* e = pos->second.get();
        e->cancelled();
        s->detach(e);
    }
    s->finalize_if_settled();
}
bool Bridge::await_ready() noexcept {
    return state_ && state_->await_ready();
}
std::optional<ConnectionId> Bridge::stage(Connect config) noexcept {
    auto s = state_;
    if (!s || s->status() != State::Phase::Open)
        return {};
    if (s->on_owner())
        return s->stage(transfer::move(config));
    auto reply = s->enqueue(
        s,
        [](Pin owner, auto result, Connect c) noexcept {
            owner->deliver(result, owner->stage(transfer::move(c)));
        },
        transfer::move(config));
    return reply ? s->take<std::optional<ConnectionId>>(*reply) : std::nullopt;
}
Result Bridge::perform(ConnectionId id, Action action) noexcept {
    auto s = state_;
    if (!s)
        return unavailable();
    if (s->finalized.sent())
        return s->closed_exists(id) ? Result(Cancelled{}) : Result(unavailable());
    auto status = s->status();
    if (status == State::Phase::Joined)
        return s->finalized.sent() && s->closed_exists(id) ? Result(Cancelled{})
                                                           : Result(unavailable());
    if (status == State::Phase::Fresh || s->on_owner())
        return unavailable();
    auto reply = s->enqueue(
        s,
        [id](Pin owner, auto result, Action action) noexcept {
            owner->perform(id, transfer::move(action), result);
        },
        transfer::move(action));
    if (reply)
        return s->take<Result>(*reply);
    if (s->status() != State::Phase::Open) {
        s->terminal_ready.wait();
        return s->closed_exists(id) ? Result(Cancelled{}) : Result(unavailable());
    }
    return unavailable(http::FailureKind::unavailable);
}
bool Bridge::cancel(ConnectionId id) noexcept {
    auto s = state_;
    if (!s)
        return false;
    if (s->finalized.sent())
        return s->closed_exists(id);
    if (s->status() == State::Phase::Fresh)
        return false;
    if (s->on_owner())
        return s->cancel(id);
    auto reply = s->enqueue(
        s, [id](Pin owner, auto result) noexcept { owner->deliver(result, owner->cancel(id)); });
    if (reply)
        return s->take<bool>(*reply);
    return s->finalized.sent() && s->closed_exists(id);
}
bool Bridge::close(ConnectionId id) noexcept {
    auto s = state_;
    if (!s)
        return true;
    if (s->finalized.sent())
        return s->closed_close(id);
    auto status = s->status();
    if (status == State::Phase::Fresh)
        return true;
    if (status == State::Phase::Joined)
        return s->finalized.sent() ? s->closed_close(id) : true;
    if (s->on_owner()) {
        auto it = s->entries.find(id.value);
        if (it == s->entries.end())
            return true;
        if (it->second->lifecycle.state() != State::EntryState::Detached ||
            it->second->operation.state() != State::OpState::Idle)
            return false;
        s->entries.erase(it);
        return true;
    }
    auto reply = s->enqueue(s, [id](Pin owner, auto result) noexcept { owner->close(id, result); });
    if (reply)
        return s->take<bool>(*reply);
    if (s->status() != State::Phase::Open) {
        s->terminal_ready.wait();
        return s->closed_close(id);
    }
    return false;
}
}
