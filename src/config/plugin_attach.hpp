#pragma once
#include "../include/pal_native/read_range.hpp"
#include "../include/pal_native/transfer.hpp"
#include <span>
#include <lease/lease.hpp>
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
inline std::string join(std::span<std::string const> values, std::string_view separator) {
    std::string result;
    bool first = true;
    for (std::string_view value : values) {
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
        Step observation() const {
            return {Code::ok, ticket, sequence, action, current, status, update, diagnostic};
        }
        Step step(Event event, Action action, std::string current, Status status, Update update,
                  std::string diagnostic) {
            if (sequence == std::numeric_limits<std::uint64_t>::max())
                return {Code::exhausted};
            auto next = target(phase, event);
            if (!next)
                return {Code::invalid};
            phase = *next;
            this->action = action;
            this->current.assign(transfer::move(current));
            this->status = status;
            this->update = update;
            this->diagnostic.assign(transfer::move(diagnostic));
            ++sequence;
            return observation();
        }
        Step step(Event event, Action action, std::string current) {
            return step(transfer::move(event), transfer::move(action), transfer::move(current),
                        Status::ok, Update::none, {});
        }

        Step finish(Status status, Update update, std::string diagnostic) {
            return step(Event::Finish, Action::done, {}, status, update,
                        transfer::move(diagnostic));
        }
        Step next_dependency() {
            if (dependency < dependencies.size())
                return step(Event::Dependency, Action::probe_dependency, dependencies[dependency]);
            return step(Event::CheckBlockers, Action::blockers, id);
        }
        Step next_restore() {
            if (restore < restores.size())
                return step(Event::ProbeRestore, Action::probe_restore, restores[restore]);
            if (errors.empty())
                return finish(Status::ok, Update::none, {});
            return finish(Status::error, Update::attached,
                          "Dependent restoration failed:\n" + join(errors, "\n"));
        }
        Step settle(Settle value) {
            if (sequence != value.sequence || action != value.action || current != value.target ||
                phase == State::Done)
                return {Code::stale};
            if (sequence == std::numeric_limits<std::uint64_t>::max())
                return {Code::exhausted};
            switch (value.action) {
            case Action::probe_dependency:
                if (auto* facts = std::get_if<DependencyFacts>(&value.payload)) {
                    if (!facts->exists || !facts->enabled)
                        return finish(Status::error, Update::load_failed,
                                      "dependency disabled or missing: " + current);
                    if (facts->rollback || !facts->generation)
                        return step(Event::AttachDependency, Action::attach_dependency, current);
                    ++dependency;
                    return next_dependency();
                }
                break;
            case Action::attach_dependency:
                if (auto* receipt = std::get_if<CallbackReceipt>(&value.payload)) {
                    if (receipt->status != Status::ok)
                        return finish(receipt->status, Update::load_failed,
                                      "dependency failed: " + current + ": " + receipt->detail);
                    ++dependency;
                    return next_dependency();
                }
                break;
            case Action::blockers:
                if (auto* names = std::get_if<Names>(&value.payload)) {
                    if (!names->values.empty())
                        return finish(Status::error, Update::load_failed,
                                      "blocked by: " + join(names->values, ", "));
                    return step(Event::AttachSelf, Action::attach_self, id);
                }
                break;
            case Action::attach_self:
                if (auto* receipt = std::get_if<CallbackReceipt>(&value.payload)) {
                    if (receipt->status != Status::ok)
                        return finish(receipt->status, Update::none, {});
                    return step(Event::ListRestore, Action::list_restore, id);
                }
                break;
            case Action::list_restore:
                if (std::holds_alternative<Names>(value.payload)) {
                    lease::access::make_rw(restores).assign(
                        std::get<Names>(transfer::move(value).payload).values);
                    return next_restore();
                }
                break;
            case Action::probe_restore:
                if (auto* facts = std::get_if<RestoreFacts>(&value.payload)) {
                    if (facts->exists && facts->enabled)
                        return step(Event::Clear, Action::clear_suspension, current);
                    ++restore;
                    return next_restore();
                }
                break;
            case Action::clear_suspension:
                if (auto* cleared = std::get_if<Cleared>(&value.payload)) {
                    if (cleared->ready)
                        return step(Event::Restore, Action::attach_restore, current);
                    ++restore;
                    return next_restore();
                }
                break;
            case Action::attach_restore:
                if (auto* receipt = std::get_if<CallbackReceipt>(&value.payload)) {
                    if (receipt->status != Status::ok)
                        errors.push_back(current + ": " + receipt->detail);
                    ++restore;
                    return next_restore();
                }
                break;
            case Action::done:
                break;
            }
            return {Code::invalid};
        }
    };
    std::map<std::uint64_t, Attempt> active_;
    std::uint64_t next_ = 1;

  public:
    [[nodiscard]] Step begin(Begin value) {
        if (!value.correlation || (value.manifest && value.id.empty()) ||
            value.id.find('\0') != value.id.npos)
            return {Code::invalid};
        if (read_range::any(active_.begin(), active_.end(),
                            [correlation = value.correlation](auto const* row) {
                                return row->second.correlation == correlation;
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
        if (read_range::any(active_.begin(), active_.end(),
                            [id = std::string_view(value.id)](auto const* row) {
                                return row->second.id == id;
                            }))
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
        Attempt a{.ticket = ticket,
                  .correlation = value.correlation,
                  .id = std::exchange(value.id, {}),
                  .dependencies = transfer::move(value).dependencies};
        auto found = active_.emplace(ticket, transfer::move(a)).first;
        return found->second.next_dependency();
    }
    [[nodiscard]] Step settle(Settle value) {
        auto found = active_.find(value.ticket);
        if (found == active_.end())
            return {Code::stale};
        return found->second.settle(transfer::move(value));
    }
    [[nodiscard]] Step observe(std::uint64_t ticket) const {
        auto found = active_.find(ticket);
        return found == active_.end() ? Step{Code::stale} : found->second.observation();
    }
    [[nodiscard]] Step lookup(std::uint64_t correlation) const {
        auto found =
            read_range::first(active_.begin(), active_.end(), [correlation](auto const* row) {
                return row->second.correlation == correlation;
            });
        return found == active_.end() ? Step{Code::stale} : found->second.observation();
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
