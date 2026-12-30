#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/read_range.hpp"
#include "../include/pal_native/transfer.hpp"
#include <lease/lease.hpp>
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
        Step advance(E event, Action action, std::string target_id, Status status,
                     std::string blocked, std::string diagnostic) {
            auto updated_phase = target(phase, event);
            if (!updated_phase)
                return {Code::invalid};
            if (pending.sequence == std::numeric_limits<std::uint64_t>::max())
                return {Code::exhausted};
            Step updated{Code::ok,
                         pending.ticket,
                         pending.sequence + 1,
                         action,
                         transfer::move(target_id),
                         status,
                         transfer::move(blocked),
                         transfer::move(diagnostic)};
            phase = *updated_phase;
            lease::access::make_rw(pending).assign(transfer::move(updated));
            return pending;
        }
        Step advance(E event, Action action) {
            return advance(transfer::move(event), transfer::move(action), {}, Status::ok, {}, {});
        }

        Step advance(E event, Action action, std::string target_id) {
            return advance(transfer::move(event), transfer::move(action), transfer::move(target_id),
                           Status::ok, {}, {});
        }

        Step finish(Status status, std::string blocked, std::string diagnostic) {
            return advance(E::Finish, Action::done, {}, status, transfer::move(blocked),
                           transfer::move(diagnostic));
        }
        Step next() {
            if (index == order.size()) {
                if (mode == Mode::shutdown)
                    return advance(E::Verify, Action::verify_empty);
                return finish(Status::ok, {}, {});
            }
            auto target_id = order[index];
            if (mode == Mode::startup)
                return advance(E::Probe, Action::probe_enabled, transfer::move(target_id));
            if (mode == Mode::detach && target_id != id)
                return advance(E::Suspend, Action::suspend, transfer::move(target_id));
            return advance(E::Detach, Action::detach, transfer::move(target_id));
        }
        Step settle(Settle value) {
            if (pending.sequence != value.sequence || pending.action != value.action ||
                pending.target != value.target || phase == S::Done)
                return {Code::stale};
            if (pending.sequence == std::numeric_limits<std::uint64_t>::max())
                return {Code::exhausted};
            switch (value.action) {
            case Action::probe_enabled:
                if (auto* fact = std::get_if<Fact>(&value.payload)) {
                    if (fact->value)
                        return advance(E::Attach, Action::attach, pending.target);
                    ++index;
                    return next();
                }
                break;
            case Action::attach:
                if (std::holds_alternative<plugin_attach::CallbackReceipt>(value.payload)) {
                    // Startup deliberately continues after an individual ordinary
                    // attach refusal; that plugin retains its own exact diagnostic.
                    ++index;
                    return next();
                }
                break;
            case Action::suspend:
                if (std::holds_alternative<Completed>(value.payload))
                    return advance(E::Detach, Action::detach, pending.target);
                break;
            case Action::detach:
                if (auto* receipt = std::get_if<plugin_attach::CallbackReceipt>(&value.payload)) {
                    if (receipt->status != Status::ok) {
                        auto status = receipt->status;
                        return finish(
                            status,
                            mode == Mode::detach && pending.target == id ? std::string{}
                                                                         : pending.target,
                            std::get<plugin_attach::CallbackReceipt>(transfer::move(value).payload)
                                .detail);
                    }
                    ++index;
                    return next();
                }
                break;
            case Action::verify_empty:
                if (auto* fact = std::get_if<Fact>(&value.payload))
                    return fact->value ? finish(Status::ok, {}, {}) : finish(Status::error, {}, {});
                break;
            case Action::done:
                break;
            }
            return {Code::invalid};
        }
    };
    std::map<std::uint64_t, Attempt> attempts_;
    std::uint64_t next_ = 1;

  public:
    [[nodiscard]] Step begin(Begin value) {
        namespace graph = plugin_dependency;
        if (static_cast<unsigned>(value.mode) > static_cast<unsigned>(Mode::shutdown) ||
            !value.correlation ||
            (value.mode == Mode::detach && value.exists && value.id.empty()) ||
            (value.mode != Mode::detach && !value.id.empty()) ||
            read_range::any(attempts_.begin(), attempts_.end(),
                            [correlation = value.correlation](auto const* row) {
                                return row->second.correlation == correlation;
                            }))
            return {Code::invalid};
        if (value.mode == Mode::detach && !value.exists)
            return {Code::ok, 0, 0, Action::done, {}, Status::not_found};
        auto order = graph::plan({value.nodes, graph::Topological{value.mode == Mode::shutdown}});
        if (order.code == graph::Code::cycle && value.mode == Mode::startup) {
            // Legacy rescan already records the cycle; bootstrap still attempts
            // unrelated enabled declarations in deterministic identity order.
            order.values.clear();
            for (auto node : transfer::Drain{std::exchange(value.nodes, {})})
                order.values.push_back(transfer::move(node).id);
            std::ranges::sort(order.values);
        } else if (order.code != graph::Code::ok) {
            return {order.code == graph::Code::cycle ? Code::cycle : Code::invalid,
                    0,
                    0,
                    Action::done,
                    {},
                    Status::error,
                    {},
                    transfer::move(order).diagnostic};
        }
        if (value.mode == Mode::detach) {
            auto dependents = graph::plan(
                {std::exchange(value.nodes, {}), graph::Dependents{value.id, true, true}});
            if (dependents.code != graph::Code::ok)
                return {Code::invalid};
            std::set<std::string, std::less<>> selected(dependents.values.begin(),
                                                        dependents.values.end());
            std::erase_if(order.values, [selected = transfer::move(selected)](std::string_view id) {
                return !selected.contains(id);
            });
            std::ranges::reverse(order.values);
            order.values.push_back(value.id);
        } else if (value.mode == Mode::shutdown)
            std::ranges::reverse(order.values);
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto ticket = next_++;
        Attempt attempt{value.correlation, value.mode, transfer::move(value).id,
                        transfer::move(order).values};
        attempt.pending.ticket = ticket;
        auto found = attempts_.emplace(ticket, transfer::move(attempt)).first;
        return found->second.next();
    }
    [[nodiscard]] Step settle(Settle value) {
        auto found = attempts_.find(value.ticket);
        if (found == attempts_.end())
            return {Code::stale};
        return found->second.settle(transfer::move(value));
    }
    [[nodiscard]] Step observe(std::uint64_t ticket) const {
        auto found = attempts_.find(ticket);
        return found == attempts_.end() ? Step{Code::stale} : found->second.pending;
    }
    [[nodiscard]] Step lookup(std::uint64_t correlation) const {
        auto found =
            read_range::first(attempts_.begin(), attempts_.end(), [correlation](auto const* row) {
                return row->second.correlation == correlation;
            });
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
