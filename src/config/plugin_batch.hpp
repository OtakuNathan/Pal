#pragma once
#include "plugin_dependency.hpp"
#include "plugin_attach.hpp"
#include <limits>
#define SM_DEF "plugin_batch_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_batch {
using Status = plugin_attach::Status;
using Number = plugin_attach::Number;
using Phase = jacquard::PluginBatchPhase;
using S = Phase::State;
using E = Phase::Event;
enum class Code { ok, invalid, stale, exhausted, unavailable, cycle };
enum class Mode { startup, detach, shutdown };
enum class Action { done, probe_enabled, attach, suspend, detach, verify_empty };
struct Begin {
    std::uint64_t correlation;
    Mode mode;
    std::string id;
    bool exists;
    std::vector<plugin_dependency::Node> nodes;
};
struct Step {
    Code code = Code::ok;
    std::uint64_t ticket = 0, sequence = 0;
    Action action = Action::done;
    std::string target{};
    Status status = Status::ok;
    std::string blocked_by{}, diagnostic{};
};
struct Fact {
    bool value;
};
struct Completed {};
using Payload = std::variant<Fact, plugin_attach::CallbackReceipt, Completed>;
struct Settle {
    std::uint64_t ticket, sequence;
    Action action;
    std::string target;
    Payload payload;
};
inline constexpr std::optional<S> target(S from, E event) noexcept {
    for (auto edge : Phase::Tab::kEdges)
        if (edge.from == from && edge.event == event)
            return edge.to;
    return {};
}
class Owner final {
    struct Attempt {
        std::uint64_t correlation;
        Mode mode;
        std::string id;
        std::vector<std::string> order;
        std::size_t index = 0;
        S phase = S::Start;
        Step pending{};
    };
    std::map<std::uint64_t, Attempt> attempts_;
    std::uint64_t next_ = 1;
    static Step advance(Attempt& a, E event, Action action, std::string id = {},
                        Status status = Status::ok, std::string blocked = {},
                        std::string diagnostic = {}) {
        auto phase = target(a.phase, event);
        if (!phase)
            return {Code::invalid};
        if (a.pending.sequence == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        a.phase = *phase;
        a.pending = {Code::ok, a.pending.ticket,   a.pending.sequence + 1, action, std::move(id),
                     status,   std::move(blocked), std::move(diagnostic)};
        return a.pending;
    }
    static Step finish(Attempt& a, Status status = Status::ok, std::string blocked = {},
                       std::string diagnostic = {}) {
        return advance(a, E::Finish, Action::done, {}, status, std::move(blocked),
                       std::move(diagnostic));
    }
    static Step next(Attempt& a) {
        if (a.index == a.order.size()) {
            if (a.mode == Mode::shutdown)
                return advance(a, E::Verify, Action::verify_empty);
            return finish(a);
        }
        auto id = a.order[a.index];
        if (a.mode == Mode::startup)
            return advance(a, E::Probe, Action::probe_enabled, std::move(id));
        if (a.mode == Mode::detach && id != a.id)
            return advance(a, E::Suspend, Action::suspend, std::move(id));
        return advance(a, E::Detach, Action::detach, std::move(id));
    }

  public:
    [[nodiscard]] Step begin(Begin value) {
        namespace graph = plugin_dependency;
        if (static_cast<unsigned>(value.mode) > static_cast<unsigned>(Mode::shutdown) ||
            !value.correlation ||
            (value.mode == Mode::detach && value.exists && value.id.empty()) ||
            (value.mode != Mode::detach && !value.id.empty()) ||
            std::ranges::any_of(attempts_, [&](auto const& row) {
                return row.second.correlation == value.correlation;
            }))
            return {Code::invalid};
        if (value.mode == Mode::detach && !value.exists)
            return {Code::ok, 0, 0, Action::done, {}, Status::not_found};
        auto order = graph::plan({value.nodes, graph::Topological{value.mode == Mode::shutdown}});
        if (order.code == graph::Code::cycle && value.mode == Mode::startup) {
            // Legacy rescan already records the cycle; bootstrap still attempts
            // unrelated enabled declarations in deterministic identity order.
            order.values.clear();
            for (auto& node : value.nodes)
                order.values.push_back(std::move(node.id));
            std::ranges::sort(order.values);
        } else if (order.code != graph::Code::ok) {
            return {order.code == graph::Code::cycle ? Code::cycle : Code::invalid,
                    0,
                    0,
                    Action::done,
                    {},
                    Status::error,
                    {},
                    std::move(order.diagnostic)};
        }
        if (value.mode == Mode::detach) {
            auto dependents =
                graph::plan({std::move(value.nodes), graph::Dependents{value.id, true, true}});
            if (dependents.code != graph::Code::ok)
                return {Code::invalid};
            std::set<std::string> selected(dependents.values.begin(), dependents.values.end());
            std::erase_if(order.values, [&](auto const& id) { return !selected.contains(id); });
            std::ranges::reverse(order.values);
            order.values.push_back(value.id);
        } else if (value.mode == Mode::shutdown)
            std::ranges::reverse(order.values);
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto ticket = next_++;
        Attempt attempt{value.correlation, value.mode, std::move(value.id),
                        std::move(order.values)};
        attempt.pending.ticket = ticket;
        auto found = attempts_.emplace(ticket, std::move(attempt)).first;
        return next(found->second);
    }
    [[nodiscard]] Step settle(Settle value) {
        auto found = attempts_.find(value.ticket);
        if (found == attempts_.end())
            return {Code::stale};
        auto& a = found->second;
        if (a.pending.sequence != value.sequence || a.pending.action != value.action ||
            a.pending.target != value.target || a.phase == S::Done)
            return {Code::stale};
        if (a.pending.sequence == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        switch (value.action) {
        case Action::probe_enabled:
            if (auto* fact = std::get_if<Fact>(&value.payload)) {
                if (fact->value)
                    return advance(a, E::Attach, Action::attach, a.pending.target);
                ++a.index;
                return next(a);
            }
            break;
        case Action::attach:
            if (std::holds_alternative<plugin_attach::CallbackReceipt>(value.payload)) {
                // Startup deliberately continues after an individual ordinary
                // attach refusal; that plugin retains its own exact diagnostic.
                ++a.index;
                return next(a);
            }
            break;
        case Action::suspend:
            if (std::holds_alternative<Completed>(value.payload))
                return advance(a, E::Detach, Action::detach, a.pending.target);
            break;
        case Action::detach:
            if (auto* receipt = std::get_if<plugin_attach::CallbackReceipt>(&value.payload)) {
                if (receipt->status != Status::ok)
                    return finish(a, receipt->status,
                                  a.mode == Mode::detach && a.pending.target == a.id
                                      ? std::string{}
                                      : a.pending.target,
                                  std::move(receipt->detail));
                ++a.index;
                return next(a);
            }
            break;
        case Action::verify_empty:
            if (auto* fact = std::get_if<Fact>(&value.payload))
                return fact->value ? finish(a) : finish(a, Status::error);
            break;
        case Action::done:
            break;
        }
        return {Code::invalid};
    }
    [[nodiscard]] Step observe(std::uint64_t ticket) const {
        auto found = attempts_.find(ticket);
        return found == attempts_.end() ? Step{Code::stale} : found->second.pending;
    }
    [[nodiscard]] Step lookup(std::uint64_t correlation) const {
        auto found = std::ranges::find_if(
            attempts_, [&](auto const& row) { return row.second.correlation == correlation; });
        return found == attempts_.end() ? Step{Code::stale} : found->second.pending;
    }
    [[nodiscard]] Code close(std::uint64_t ticket) {
        auto found = attempts_.find(ticket);
        if (found == attempts_.end())
            return Code::stale;
        if (found->second.phase != S::Done && target(found->second.phase, E::Abort) != S::Done)
            return Code::invalid;
        attempts_.erase(found);
        return Code::ok;
    }
    [[nodiscard]] std::size_t active() const noexcept {
        return attempts_.size();
    }
};
}
