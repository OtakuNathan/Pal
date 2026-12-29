#pragma once
#include "pal_native/transfer.hpp"
#include <functional>
#include <utility>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#define SM_DEF "pending_control_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::control {
struct PendingMachine final : jacquard::PendingControlPhase::Machine<PendingMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>,
                                  std::reference_wrapper<PendingMachine const>) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(PendingMachine::validate_rulebook());

enum class PendingCode : unsigned { ok, missing, stale, invalid, busy, not_due, expired };
enum class PendingStage : unsigned { absent, waiting, confirm, think, executing };
enum class PendingEvent : unsigned { confirm, begin, pause, need_compact, remove, expire, renew };
struct PendingKey {
    std::string scope, kind;
};
struct PendingPublication {
    PendingKey key;
    std::string id;
    std::uint64_t deadline;
    bool sensitive;
    PendingStage initial;
};
struct PendingTransition {
    PendingKey key;
    std::string id;
    std::uint64_t token;
    PendingEvent event;
    std::uint64_t time;
};
struct PendingReceipt {
    PendingCode code = PendingCode::missing;
    std::uint64_t token = 0, retired = 0;
    PendingStage stage = PendingStage::absent;
    bool confirmed = false;
};
struct RetiredControls {
    PendingCode code = PendingCode::ok;
    std::vector<std::uint64_t> tokens;
};

class PendingControls final {
    using State = PendingMachine::State;
    using Event = PendingMachine::Event;
    using Key = std::pair<std::string, std::string>;
    struct Draft {
        PendingMachine machine;
        std::uint64_t token, deadline;
        std::string id;
        bool sensitive, confirmed = false;
    };
    std::map<Key, Draft> drafts_;
    std::uint64_t serial_ = 1;
    bool closed_ = false;

    static PendingStage stage(State value) noexcept {
        switch (value) {
        case State::Waiting:
            return PendingStage::waiting;
        case State::Confirm:
            return PendingStage::confirm;
        case State::Think:
            return PendingStage::think;
        case State::ExecutingGeneric:
        case State::ExecutingModel:
            return PendingStage::executing;
        default:
            return PendingStage::absent;
        }
    }
    static PendingReceipt facts(Draft const* value, std::uint64_t retired) noexcept {
        return {PendingCode::ok, value->token, retired, stage(value->machine.state()),
                value->confirmed};
    }

  public:
    [[nodiscard]] PendingReceipt publish(PendingPublication input) {
        if (closed_ || !serial_ || input.key.scope.empty() || input.key.kind.empty() ||
            input.id.empty() || !input.deadline)
            return {PendingCode::invalid};
        auto key = Key{std::exchange(input.key.scope, {}), std::exchange(input.key.kind, {})};
        bool model = key.second == "model_switch";
        Draft fresh{PendingMachine{}, serial_, input.deadline, std::exchange(input.id, {}),
                    input.sensitive};
        bool ok = model ? (input.initial == PendingStage::confirm
                               ? fresh.machine.dispatch<Event::PublishConfirm>()
                               : input.initial == PendingStage::think &&
                                     fresh.machine.dispatch<Event::PublishThink>())
                        : input.initial == PendingStage::waiting &&
                              fresh.machine.dispatch<Event::PublishWaiting>();
        if (!ok)
            return {PendingCode::invalid};
        auto found = drafts_.find(key);
        std::uint64_t retired = 0;
        if (found != drafts_.end()) {
            if (stage(found->second.machine.state()) == PendingStage::executing)
                return {PendingCode::busy};
            // Retire the exact displaced draft before replacing its entry.
            if (!found->second.machine.dispatch<Event::Remove>())
                return {PendingCode::invalid};
            retired = found->second.token;
        }
        auto stored = drafts_.insert_or_assign(transfer::move(key), transfer::move(fresh)).first;
        ++serial_;
        return facts(&stored->second, retired);
    }

    [[nodiscard]] PendingReceipt lookup(PendingKey query) const {
        auto found =
            drafts_.find(Key{std::exchange(query.scope, {}), std::exchange(query.kind, {})});
        return found == drafts_.end() ? PendingReceipt{} : facts(&found->second, 0);
    }

    [[nodiscard]] PendingReceipt transition(PendingTransition input) {
        auto found = drafts_.find(
            Key{std::exchange(input.key.scope, {}), std::exchange(input.key.kind, {})});
        if (found == drafts_.end())
            return {};
        auto* draft = &found->second;
        if (!input.token || input.token != draft->token || input.id != draft->id)
            return {PendingCode::stale};
        auto phase = draft->machine.state();
        bool ok = false;
        if ((input.event == PendingEvent::confirm || input.event == PendingEvent::begin) &&
            input.time >= draft->deadline)
            return {PendingCode::expired};
        switch (input.event) {
        case PendingEvent::confirm:
            ok = draft->machine.dispatch<Event::ConfirmCompact>();
            if (ok)
                draft->confirmed = true;
            break;
        case PendingEvent::begin:
            ok = phase == State::Waiting ? draft->machine.dispatch<Event::BeginGeneric>()
                                         : draft->machine.dispatch<Event::BeginModel>();
            break;
        case PendingEvent::pause:
            if (!input.time)
                return {PendingCode::invalid};
            ok = draft->machine.dispatch<Event::PauseGeneric>();
            if (ok)
                draft->deadline = input.time;
            break;
        case PendingEvent::need_compact:
            if (draft->confirmed || !input.time)
                return {PendingCode::invalid};
            ok = draft->machine.dispatch<Event::NeedCompact>();
            if (ok)
                draft->deadline = input.time;
            break;
        case PendingEvent::expire:
            if (stage(phase) == PendingStage::executing)
                return {PendingCode::busy};
            if (input.time < draft->deadline)
                return {PendingCode::not_due};
            ok = draft->machine.dispatch<Event::Expire>();
            break;
        case PendingEvent::remove:
            ok = draft->machine.dispatch<Event::Remove>();
            break;
        case PendingEvent::renew:
            if (!input.time)
                return {PendingCode::invalid};
            draft->deadline = input.time;
            return facts(draft, 0);
        }
        if (!ok)
            return {PendingCode::invalid};
        auto result = facts(draft, 0);
        if (draft->machine.state() == State::Retired) {
            result.retired = draft->token;
            drafts_.erase(found);
        }
        return result;
    }

    [[nodiscard]] RetiredControls invalidate(bool closing) {
        RetiredControls result;
        result.tokens.reserve(drafts_.size());
        for (auto it = drafts_.begin(); it != drafts_.end();) {
            if (!closing && !it->second.sensitive) {
                ++it;
                continue;
            }
            if (!it->second.machine.dispatch<Event::Remove>())
                return {PendingCode::invalid, transfer::move(result).tokens};
            result.tokens.push_back(it->second.token);
            drafts_.erase(it++);
        }
        if (closing)
            closed_ = true;
        return result;
    }
};
}
