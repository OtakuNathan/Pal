#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#define SM_DEF "plugin_attach_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_attach {
using Phase = jacquard::PluginAttachPhase;
using State = Phase::State;
using Event = Phase::Event;
enum class Code { ok, invalid, stale, exhausted, unavailable };
enum class Status { ok, error, queued, unsupported, invalid, not_found, retry, skipped, forbidden };
enum class Action {
    done,
    probe_dependency,
    attach_dependency,
    blockers,
    attach_self,
    list_restore,
    probe_restore,
    clear_suspension,
    attach_restore
};
enum class Update { none, load_failed, attached };
struct Number {
    std::uint64_t value;
};
struct Begin {
    std::uint64_t correlation;
    std::string id;
    bool rollback, removal, manifest;
    std::vector<std::string> dependencies;
};
struct Step {
    Code code = Code::ok;
    std::uint64_t ticket = 0, sequence = 0;
    Action action = Action::done;
    std::string target{};
    Status status = Status::ok;
    Update update = Update::none;
    std::string diagnostic{};
};
struct DependencyFacts {
    bool exists, enabled, generation, rollback;
};
struct CallbackReceipt {
    Status status;
    std::string detail;
};
struct Names {
    std::vector<std::string> values;
};
struct RestoreFacts {
    bool exists, enabled;
};
struct Cleared {
    bool ready;
};
using Payload = std::variant<DependencyFacts, CallbackReceipt, Names, RestoreFacts, Cleared>;
struct Settle {
    std::uint64_t ticket, sequence;
    Action action;
    std::string target;
    Payload payload;
};
inline constexpr std::optional<State> target(State from, Event event) noexcept {
    auto edges = Phase::Tab::kEdges;
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == from && edges[i].event == event)
            return edges[i].to;
    return {};
}
inline std::string join(std::vector<std::string> values, std::string_view separator) {
    std::string result;
    bool first = true;
    for (auto& value : values) {
        if (!first)
            result += separator;
        first = false;
        result += value;
    }
    return result;
}
// Detached lifecycle continuation authority. All effects are explicit
// observations or receipts from the existing callback/persistence facet.
class Owner final {
    struct Attempt {
        std::uint64_t ticket, sequence = 0, correlation = 0;
        std::string id;
        State phase = State::Start;
        Action action = Action::done;
        std::string current{};
        Status status = Status::ok;
        Update update = Update::none;
        std::string diagnostic{};
        std::vector<std::string> dependencies{}, restores{}, errors{};
        std::size_t dependency = 0, restore = 0;
    };
    std::map<std::uint64_t, Attempt> active_;
    std::uint64_t next_ = 1;
    static Step observation(Attempt const& a) {
        return {Code::ok,  a.ticket, a.sequence, a.action,
                a.current, a.status, a.update,   a.diagnostic};
    }
    static Step step(Attempt& a, Event event, Action action, std::string current,
                     Status status = Status::ok, Update update = Update::none,
                     std::string diagnostic = {}) {
        if (a.sequence == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto next = target(a.phase, event);
        if (!next)
            return {Code::invalid};
        a.phase = *next;
        a.action = action;
        a.current = std::move(current);
        a.status = status;
        a.update = update;
        a.diagnostic = std::move(diagnostic);
        ++a.sequence;
        return observation(a);
    }
    static Step finish(Attempt& a, Status status, Update update = Update::none,
                       std::string diagnostic = {}) {
        return step(a, Event::Finish, Action::done, {}, status, update, std::move(diagnostic));
    }
    static Step next_dependency(Attempt& a) {
        if (a.dependency < a.dependencies.size())
            return step(a, Event::Dependency, Action::probe_dependency,
                        a.dependencies[a.dependency]);
        return step(a, Event::CheckBlockers, Action::blockers, a.id);
    }
    static Step next_restore(Attempt& a) {
        if (a.restore < a.restores.size())
            return step(a, Event::ProbeRestore, Action::probe_restore, a.restores[a.restore]);
        if (a.errors.empty())
            return finish(a, Status::ok);
        return finish(a, Status::error, Update::attached,
                      "Dependent restoration failed:\n" + join(std::move(a.errors), "\n"));
    }

  public:
    [[nodiscard]] Step begin(Begin value) {
        if (!value.correlation || (value.manifest && value.id.empty()) ||
            value.id.find('\0') != value.id.npos)
            return {Code::invalid};
        if (std::ranges::any_of(active_, [&](auto const& row) {
                return row.second.correlation == value.correlation;
            }))
            return {Code::invalid};
        if (value.rollback)
            return {Code::ok, 0, 0, Action::done, {}, Status::error};
        if (value.removal)
            return {Code::ok,
                    0,
                    0,
                    Action::done,
                    {},
                    Status::error,
                    Update::load_failed,
                    "plugin uninstall is pending or completed"};
        if (std::ranges::any_of(active_,
                                [&](auto const& row) { return row.second.id == value.id; }))
            return {Code::ok,
                    0,
                    0,
                    Action::done,
                    {},
                    Status::error,
                    Update::load_failed,
                    "plugin dependency cycle at " + value.id};
        if (!value.manifest)
            return {Code::ok, 0, 0, Action::done, {}, Status::not_found};
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto ticket = next_++;
        Attempt a{ticket, 0, value.correlation, std::move(value.id)};
        a.dependencies = std::move(value.dependencies);
        auto found = active_.emplace(ticket, std::move(a)).first;
        return next_dependency(found->second);
    }
    [[nodiscard]] Step settle(Settle value) {
        auto found = active_.find(value.ticket);
        if (found == active_.end())
            return {Code::stale};
        auto& a = found->second;
        if (a.sequence != value.sequence || a.action != value.action || a.current != value.target ||
            a.phase == State::Done)
            return {Code::stale};
        if (a.sequence == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        switch (value.action) {
        case Action::probe_dependency:
            if (auto* facts = std::get_if<DependencyFacts>(&value.payload)) {
                if (!facts->exists || !facts->enabled)
                    return finish(a, Status::error, Update::load_failed,
                                  "dependency disabled or missing: " + a.current);
                if (facts->rollback || !facts->generation)
                    return step(a, Event::AttachDependency, Action::attach_dependency, a.current);
                ++a.dependency;
                return next_dependency(a);
            }
            break;
        case Action::attach_dependency:
            if (auto* receipt = std::get_if<CallbackReceipt>(&value.payload)) {
                if (receipt->status != Status::ok)
                    return finish(a, receipt->status, Update::load_failed,
                                  "dependency failed: " + a.current + ": " + receipt->detail);
                ++a.dependency;
                return next_dependency(a);
            }
            break;
        case Action::blockers:
            if (auto* names = std::get_if<Names>(&value.payload)) {
                if (!names->values.empty())
                    return finish(a, Status::error, Update::load_failed,
                                  "blocked by: " + join(std::move(names->values), ", "));
                return step(a, Event::AttachSelf, Action::attach_self, a.id);
            }
            break;
        case Action::attach_self:
            if (auto* receipt = std::get_if<CallbackReceipt>(&value.payload)) {
                if (receipt->status != Status::ok)
                    return finish(a, receipt->status);
                return step(a, Event::ListRestore, Action::list_restore, a.id);
            }
            break;
        case Action::list_restore:
            if (auto* names = std::get_if<Names>(&value.payload)) {
                a.restores = std::move(names->values);
                return next_restore(a);
            }
            break;
        case Action::probe_restore:
            if (auto* facts = std::get_if<RestoreFacts>(&value.payload)) {
                if (facts->exists && facts->enabled)
                    return step(a, Event::Clear, Action::clear_suspension, a.current);
                ++a.restore;
                return next_restore(a);
            }
            break;
        case Action::clear_suspension:
            if (auto* cleared = std::get_if<Cleared>(&value.payload)) {
                if (cleared->ready)
                    return step(a, Event::Restore, Action::attach_restore, a.current);
                ++a.restore;
                return next_restore(a);
            }
            break;
        case Action::attach_restore:
            if (auto* receipt = std::get_if<CallbackReceipt>(&value.payload)) {
                if (receipt->status != Status::ok)
                    a.errors.push_back(a.current + ": " + receipt->detail);
                ++a.restore;
                return next_restore(a);
            }
            break;
        case Action::done:
            break;
        }
        return {Code::invalid};
    }
    [[nodiscard]] Step observe(std::uint64_t ticket) const {
        auto found = active_.find(ticket);
        return found == active_.end() ? Step{Code::stale} : observation(found->second);
    }
    [[nodiscard]] Step lookup(std::uint64_t correlation) const {
        auto found = std::ranges::find_if(
            active_, [&](auto const& row) { return row.second.correlation == correlation; });
        return found == active_.end() ? Step{Code::stale} : observation(found->second);
    }
    [[nodiscard]] Code close(std::uint64_t ticket) {
        auto found = active_.find(ticket);
        if (found == active_.end())
            return Code::stale;
        if (found->second.phase != State::Done &&
            target(found->second.phase, Event::Abort) != State::Done)
            return Code::invalid;
        active_.erase(found);
        return Code::ok;
    }
    [[nodiscard]] std::size_t active() const noexcept {
        return active_.size();
    }
};
}
