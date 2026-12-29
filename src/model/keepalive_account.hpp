#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/keepalive_account_values.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <exception>
#define SM_DEF "keepalive_account_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::keepalive {
struct AccountMachine final : jacquard::ModelKeepaliveAccountPhase::Machine<AccountMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(AccountMachine::validate_rulebook());
inline bool complete(Usage usage) noexcept {
    return usage.final && usage.partition && usage.output_reported && !usage.anomaly;
}
inline bool valid_time(double time) noexcept {
    return std::isfinite(time) && time >= 0;
}
inline bool valid_terms(Terms terms) noexcept {
    return std::isfinite(terms.read) && terms.read > 0 && std::isfinite(terms.write) &&
           terms.write > 0 && std::isfinite(terms.output) && terms.output >= 0 &&
           std::isfinite(terms.price) && terms.price >= 0 && terms.ttl > 0;
}
inline std::uint64_t action_budget(Terms terms) noexcept {
    auto ratio = terms.write / terms.read;
    if (ratio >= 21.)
        return 19;
    if (ratio < 2.)
        return 0;
    // The persisted billing multiplier is decimal. Correct the one-ulp
    // representation error at an integral quotient, not a whole-action change.
    return static_cast<std::uint64_t>(
               std::floor(std::nextafter(ratio, std::numeric_limits<double>::infinity()))) -
           2;
}
class Book {
    using State = AccountMachine::State;
    using Event = AccountMachine::Event;
    struct Account {
        AccountMachine phase;
        std::uint64_t id;
        std::string epoch, binding, provider;
        Terms terms;
        std::uint64_t target, uncached, attempts = 0, renewals = 0;
        double expires, spent = 0, last_cost = 0;
        std::string stopped;
        State state() const noexcept {
            return phase.state();
        }
        template <Event E> void advance() noexcept {
            if (!phase.dispatch<E>())
                std::terminate();
        }
        double next_cost() const noexcept {
            return std::max(last_cost, static_cast<double>(target) * terms.read +
                                           static_cast<double>(uncached) + 64 +
                                           static_cast<double>(terms.output_limit) * terms.output);
        }
        Decision decision(double now) const noexcept {
            if (state() != State::Idle || now >= expires)
                return Decision::stop;
            auto budget = action_budget(terms);
            if (attempts + 1 >= budget ||
                spent + next_cost() + static_cast<double>(target) * terms.read >=
                    static_cast<double>(target) * terms.write)
                return renewals ? Decision::compact : Decision::stop;
            return Decision::heartbeat;
        }
        Receipt receipt(double now, bool accepted) const {
            auto value = Receipt{
                Code::ok, accepted, id,    attempts,  renewals, action_budget(terms), target,
                uncached, expires,  spent, last_cost, terms,    decision(now),        stopped};
            value.in_flight = state() == State::Renewing || state() == State::Detached;
            value.claimed = state() == State::Claimed;
            value.release_carrier =
                !value.in_flight &&
                (state() == State::Stopped || now >= expires ||
                 (state() != State::Claimed && value.decision == Decision::stop));
            return value;
        }
        bool valid_compact(double now) const noexcept {
            return state() == State::Claimed && renewals && now < expires;
        }
        bool match(Command const* command) const noexcept {
            return (!command->id || command->id == id) && command->epoch == epoch &&
                   command->binding == binding;
        }
        bool settle(Command command, bool current) {
            if (state() != (current ? State::Renewing : State::Detached))
                return false;
            auto previous = spent;
            auto usage = command.usage;
            if (usage.cost_reported && terms.price > 0)
                spent += usage.cost * 1000000 / terms.price;
            else if (complete(usage))
                spent += static_cast<double>(usage.cached) * terms.read +
                         static_cast<double>(usage.written) * terms.write +
                         static_cast<double>(usage.uncached) +
                         static_cast<double>(usage.output) * terms.output;
            else
                spent += next_cost();
            last_cost = spent - previous;
            if (!current) {
                advance<Event::JoinDetached>();
                return false;
            }
            if (!command.rejection.empty() || !command.accepted || !complete(usage) ||
                usage.written || usage.cached < target || usage.output > terms.output_limit ||
                (!provider.empty() && command.provider != provider) ||
                command.started + static_cast<double>(terms.ttl) <= command.now) {
                stopped.assign(command.rejection.empty() ? "renewal_not_confirmed"
                                                         : std::exchange(command.rejection, {}));
                advance<Event::Fail>();
                return false;
            }
            ++renewals;
            expires = command.started + static_cast<double>(terms.ttl);
            advance<Event::Renew>();
            return true;
        }
    };
    std::uint64_t next_ = 1;
    std::optional<Account> current_;
    std::map<std::uint64_t, Account> detached_;
    bool clear() {
        if (!current_)
            return true;
        if (current_->state() == State::Renewing) {
            if (detached_.size() >= 64)
                return false;
            current_->advance<Event::Detach>();
            auto id = current_->id;
            detached_.try_emplace(id, *std::exchange(current_, std::nullopt));
        }
        current_.reset();
        return true;
    }
    static Receipt error(Code code) {
        Receipt value;
        value.code = code;
        return value;
    }

  public:
    Receipt apply(Command command) {
        if (!valid_time(command.now) || !valid_time(command.started) ||
            (command.usage.cost_reported && !valid_time(command.usage.cost)))
            return error(Code::invalid);
        if (command.action == Action::clear)
            return clear() ? Receipt{} : error(Code::capacity);
        if (command.action == Action::capture) {
            if (command.epoch.empty() || command.binding.empty() || !valid_terms(command.terms) ||
                command.started > command.now ||
                command.usage.cached >
                    std::numeric_limits<std::uint64_t>::max() - command.usage.written)
                return error(Code::invalid);
            if (!clear())
                return error(Code::capacity);
            auto target = command.usage.cached + command.usage.written;
            if (!complete(command.usage) || !target)
                return {};
            if (!next_)
                return error(Code::capacity);
            auto terms = command.terms;
            if (command.usage.input > 272000 && terms.ttl == 1800) {
                terms.price *= 2;
                terms.output *= .75;
            }
            if (!valid_terms(terms))
                return error(Code::invalid);
            current_.emplace(Account{{},
                                     next_++,
                                     std::exchange(command.epoch, {}),
                                     std::exchange(command.binding, {}),
                                     std::exchange(command.provider, {}),
                                     terms,
                                     target,
                                     command.usage.uncached,
                                     0,
                                     0,
                                     command.started + static_cast<double>(terms.ttl),
                                     0,
                                     0,
                                     {}});
            return current_->receipt(command.now, true);
        }
        if (command.action == Action::settle) {
            if (!command.id || command.started > command.now)
                return error(Code::invalid);
            if (current_ && current_->id == command.id && current_->match(&command)) {
                if (current_->state() != State::Renewing)
                    return error(Code::invalid);
                auto now = command.now;
                auto renewed = current_->settle(transfer::move(command), true);
                return current_->receipt(now, renewed);
            }
            auto old = detached_.find(command.id);
            if (old == detached_.end() || !old->second.match(&command))
                return error(Code::invalid);
            auto now = command.now;
            old->second.settle(transfer::move(command), false);
            auto value = old->second.receipt(now, false);
            detached_.erase(old);
            return value;
        }
        if (!current_)
            return {};
        auto* a = &*current_;
        if (command.action == Action::snapshot || command.action == Action::retire) {
            if (!command.binding.empty() && command.binding != a->binding)
                return {};
            return a->receipt(command.now, true);
        }
        if (!a->match(&command))
            return {};
        switch (command.action) {
        case Action::begin:
            if (a->decision(command.now) != Decision::heartbeat)
                return a->receipt(command.now, false);
            a->advance<Event::Begin>();
            ++a->attempts;
            return a->receipt(command.now, true);
        case Action::current:
            return a->receipt(command.now,
                              a->state() == State::Renewing && command.now < a->expires);
        case Action::claim:
            if (a->decision(command.now) != Decision::compact)
                return a->receipt(command.now, false);
            a->advance<Event::Claim>();
            return a->receipt(command.now, true);
        case Action::valid:
            return a->receipt(command.now, a->valid_compact(command.now));
        case Action::consume:
            if (!a->valid_compact(command.now))
                return a->receipt(command.now, false);
            a->advance<Event::Consume>();
            {
                auto result = a->receipt(command.now, true);
                current_.reset();
                return result;
            }
        default:
            return error(Code::invalid);
        }
    }
};
}
