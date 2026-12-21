#pragma once
#include "plugin_attach.hpp"
#define SM_DEF "plugin_scope_cleanup_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_scope_cleanup {
using Number = plugin_attach::Number;
using Phase = jacquard::PluginScopeCleanupPhase;
using State = Phase::State;
using Event = Phase::Event;
enum class Code { ok, invalid, stale, exhausted, unavailable, busy };
enum class Outcome { success, failure, pending };
struct Slot {
    Code code = Code::ok;
    std::uint64_t ticket = 0, token = 0, sequence = 0;
    State state = State::Ready;
    std::string diagnostic{};
};
struct Claim {
    std::uint64_t ticket, token, sequence;
};
struct Settlement {
    Claim claim;
    Outcome outcome;
    std::string diagnostic;
};
struct View {
    Code code = Code::ok;
    std::vector<std::uint64_t> tokens{};
};
inline constexpr std::optional<State> target(State from, Event event) noexcept {
    for (auto edge : Phase::Tab::kEdges)
        if (edge.from == from && edge.event == event)
            return edge.to;
    return {};
}
class Owner final {
    std::vector<Slot> entries_;
    std::optional<Slot> last_;
    std::uint64_t next_ = 1;
    static bool exact(Slot const& s, Claim c) noexcept {
        return s.ticket == c.ticket && s.token == c.token && s.sequence == c.sequence;
    }

  public:
    [[nodiscard]] Slot head() const {
        return entries_.empty() ? Slot{} : entries_.back();
    }
    [[nodiscard]] Slot lookup(std::uint64_t token) const {
        auto found = std::ranges::find(entries_, token, &Slot::token);
        return found == entries_.end() ? Slot{} : *found;
    }
    [[nodiscard]] View read() const {
        View result;
        result.tokens.reserve(entries_.size());
        for (auto const& slot : entries_)
            result.tokens.push_back(slot.token);
        return result;
    }
    [[nodiscard]] Slot push(std::uint64_t token) {
        if (!token || lookup(token).ticket)
            return {Code::invalid};
        if (!entries_.empty() && entries_.back().state != State::Ready)
            return {Code::busy};
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        entries_.push_back({Code::ok, next_++, token, 0, State::Ready});
        return entries_.back();
    }
    [[nodiscard]] Slot begin(Claim claim) {
        if (entries_.empty() || !exact(entries_.back(), claim))
            return {Code::stale};
        auto& entry = entries_.back();
        auto state =
            target(entry.state, entry.state == State::Waiting ? Event::Poll : Event::Invoke);
        if (!state)
            return {Code::busy};
        if (entry.sequence == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        entry.state = *state;
        entry.diagnostic.clear();
        ++entry.sequence;
        return entry;
    }
    [[nodiscard]] Slot settle(Settlement value) {
        if (entries_.empty() || !exact(entries_.back(), value.claim))
            return {Code::stale};
        if (static_cast<unsigned>(value.outcome) > 2 ||
            (value.outcome == Outcome::success) != value.diagnostic.empty())
            return {Code::invalid};
        auto event = value.outcome == Outcome::success   ? Event::Success
                     : value.outcome == Outcome::failure ? Event::Failure
                                                         : Event::Pending;
        auto& entry = entries_.back();
        auto state = target(entry.state, event);
        if (!state)
            return {Code::invalid};
        entry.state = *state;
        entry.diagnostic = std::move(value.diagnostic);
        last_ = entry;
        if (entry.state == State::Done)
            entries_.pop_back();
        return *last_;
    }
    [[nodiscard]] Slot settlement(Claim claim) const {
        return last_ && exact(*last_, claim) ? *last_ : Slot{Code::stale};
    }
};
}
