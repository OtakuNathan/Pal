#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>
#define SM_DEF "snapshot_transaction.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::persistence::snapshot_transaction {
enum class Mode : int { capture, restore, reset };
enum class Action : int { capture = 1, prepare, install, finish, reset, done, failed };
enum class Code : int { ok, invalid, stale, wrong_owner, exhausted };
enum class Result : int { success, failed, cancelled };
struct Query {
    Mode mode;
    std::vector<std::string> modules;
};
struct Step {
    Code code = Code::ok;
    Action action = Action::failed;
    std::uint64_t ticket{};
    std::size_t index{};
    std::string module;
    std::vector<std::string> failures;
};
struct Receipt {
    Action action;
    std::uint64_t ticket;
    std::size_t index;
    std::string module;
    Result result;
    std::string diagnostic;
};
struct Ack {
    Code code = Code::ok;
    bool continue_after_failure = false;
};
struct Machine final : jacquard::ResidentSnapshotTransaction::Machine<Machine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Machine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Machine::validate_rulebook());

class Transaction {
    using State = Machine::State;
    using Event = Machine::Event;
    Machine phase_;
    std::vector<std::string> modules_;
    std::vector<std::string> failures_;
    std::size_t position_{};
    std::uint64_t next_ticket_ = 1;
    std::optional<Step> pending_;
    Code rejected_ = Code::ok;
    const std::thread::id owner_ = std::this_thread::get_id();
    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }
    bool terminal() const noexcept {
        return phase_.state() == State::Done || phase_.state() == State::Failed;
    }
    Action action() const noexcept {
        switch (phase_.state()) {
        case State::Capture:
            return Action::capture;
        case State::Prepare:
            return Action::prepare;
        case State::Install:
            return Action::install;
        case State::Finish:
            return Action::finish;
        case State::Reset:
            return Action::reset;
        case State::Done:
            return Action::done;
        default:
            return Action::failed;
        }
    }
    bool advance() noexcept {
        if (position_ != modules_.size() || pending_ || terminal())
            return false;
        bool failed_reset = phase_.state() == State::Reset && !failures_.empty();
        auto changed =
            failed_reset ? phase_.dispatch<Event::Fail>() : phase_.dispatch<Event::Advance>();
        if (changed)
            position_ = 0;
        return changed;
    }

  public:
    explicit Transaction(Query query) : modules_(std::move(query.modules)) {
        std::set<std::string> identities;
        for (auto const& id : modules_)
            if (id.empty() || id.find('\0') != std::string::npos || !identities.insert(id).second)
                rejected_ = Code::invalid;
        if (rejected_ == Code::ok) {
            bool started = false;
            switch (query.mode) {
            case Mode::capture:
                started = phase_.dispatch<Event::StartCapture>();
                break;
            case Mode::restore:
                started = phase_.dispatch<Event::StartRestore>();
                break;
            case Mode::reset:
                started = phase_.dispatch<Event::StartReset>();
                break;
            }
            if (!started)
                rejected_ = Code::invalid;
        }
        if (rejected_ != Code::ok)
            (void)phase_.dispatch<Event::Fail>();
    }
    [[nodiscard]] Step next() {
        if (!on_owner())
            return {Code::wrong_owner};
        if (rejected_ != Code::ok)
            return {rejected_};
        if (pending_)
            return *pending_;
        while (!terminal() && position_ == modules_.size())
            if (!advance())
                return {Code::invalid};
        if (terminal())
            return {Code::ok, action(), 0, 0, {}, failures_};
        if (!next_ticket_)
            return {Code::exhausted};
        auto index = action() == Action::reset ? modules_.size() - 1 - position_ : position_;
        pending_ = Step{Code::ok, action(), next_ticket_++, index, modules_[index], {}};
        return *pending_;
    }
    [[nodiscard]] Ack acknowledge(Receipt receipt) {
        if (!on_owner())
            return {Code::wrong_owner};
        if (rejected_ != Code::ok)
            return {rejected_};
        if (!pending_ || receipt.action != pending_->action || receipt.ticket != pending_->ticket ||
            receipt.index != pending_->index || receipt.module != pending_->module)
            return {Code::stale};
        if ((receipt.result != Result::success && receipt.result != Result::failed &&
             receipt.result != Result::cancelled) ||
            (receipt.result == Result::success && !receipt.diagnostic.empty()))
            return {Code::invalid};
        bool failed = receipt.result != Result::success;
        bool continue_reset = receipt.result == Result::failed && receipt.action == Action::reset;
        if (failed)
            failures_.push_back(receipt.module + ": " + receipt.diagnostic);
        pending_.reset();
        if (failed && !continue_reset) {
            if (!phase_.dispatch<Event::Fail>())
                return {Code::invalid};
            return {};
        }
        ++position_;
        return {Code::ok, continue_reset};
    }
};
}
