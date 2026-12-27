#pragma once
#include <optional>
#include <lease/lease.hpp>
#include "../include/pal_native/transfer.hpp"
#include <cstdint>
#include <limits>
#include <string_view>
#include "../include/pal_native/plugin_service.hpp"
#include <string>
#include <utility>
#include <variant>
#include <nlohmann/json.hpp>
#define SM_DEF "plugin_switch_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_switch {
using Phase = jacquard::PluginSwitchPhase;
using State = Phase::State;
using Event = Phase::Event;
enum class Code {
    ok,
    invalid,
    incompatible,
    unauthorized,
    conflict,
    busy,
    stale,
    exhausted,
    illegal
};
using Ticket = std::uint64_t;

// Generated package payload. Compare the exact verified bytes, including order.
// Caller supplies the host's frozen declaration, never an untrusted reference schema.
class Surface {
    std::string bytes_;
    explicit Surface(std::string bytes) : bytes_(transfer::move(bytes)) {}

  public:
    static std::variant<Surface, Code> read(std::string bytes) {
        if (bytes.empty() || bytes.size() > 1024 * 1024)
            return Code::invalid;
        auto rows = nlohmann::json::parse(bytes, nullptr, false);
        if (!rows.is_array() || rows.empty())
            return Code::invalid;
        for (auto row = rows.begin(); row != rows.end(); ++row) {
            if (!row->is_object() || row->size() != 4)
                return Code::invalid;
            for (auto key : {"alias", "canonical", "description"}) {
                auto value = row->find(key);
                if (value == row->end() || !value->is_string() ||
                    value->get<std::string>().find_first_not_of(" \t\r\n") == std::string::npos)
                    return Code::invalid;
            }
            auto alias = row->find("alias")->get<std::string>();
            if (alias.size() > 64 ||
                alias.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                    std::string::npos)
                return Code::invalid;
            for (auto prior = rows.begin(); prior != row; ++prior)
                if (*prior->find("alias") == alias ||
                    *prior->find("canonical") == *row->find("canonical"))
                    return Code::invalid;
            auto schema = row->find("input_schema");
            if (schema == row->end() || !schema->is_object())
                return Code::invalid;
            auto type = schema->find("type"), props = schema->find("properties"),
                 required = schema->find("required");
            if (type == schema->end() || *type != "object" || props == schema->end() ||
                !props->is_object())
                return Code::invalid;
            if (required != schema->end()) {
                if (!required->is_array())
                    return Code::invalid;
                for (auto name = required->begin(); name != required->end(); ++name)
                    if (!name->is_string() || !props->contains(name->get<std::string>()))
                        return Code::invalid;
            }
        }
        return Surface(transfer::move(bytes));
    }
    bool matches(std::string_view payload) const noexcept {
        return payload == bytes_;
    }
};

// Owner-loop only. This group has one binding for all of its direct aliases.
// No handler may escape the captured execution generation. Settlement bypasses
// new-call admission, so checking idle never prevents a pending ACK.
struct Binding {
    std::string provider;
    Ticket generation{}, attachment{};
};
// Local grant supplied by the trusted lifecycle owner. Never decoded from the wire.
struct Grant {
    Ticket expected, attachment;
    std::string provider;
};
class Slot final {
    Surface contract_;
    Binding active_{};
    std::optional<Binding> candidate_;
    Ticket issued_{}, last_attachment_{};
    [[nodiscard]] std::variant<Ticket, Code> fence(Binding candidate) {
        if (issued_ == std::numeric_limits<Ticket>::max())
            return Code::exhausted;
        if (!step(Event::Prepare))
            return Code::illegal;
        candidate.generation = ++issued_;
        candidate_.emplace(transfer::move(candidate));
        return issued_;
    }
    State state_ = State::Open;
    bool step(Event event) noexcept {
        for (std::size_t i = 0; i < Phase::kNumEdges; ++i) {
            auto edge = Phase::Tab::kEdges[i];
            if (edge.from == state_ && edge.event == event) {
                state_ = edge.to;
                return true;
            }
        }
        return false;
    }

  public:
    explicit Slot(Surface contract) : contract_(transfer::move(contract)) {}
    Slot(Slot const&) = delete;
    Slot& operator=(Slot const&) = delete;
    bool admits(Ticket generation) const noexcept {
        return state_ == State::Open && generation == active_.generation;
    }
    Binding binding() const {
        return active_;
    }
    [[nodiscard]] std::variant<Ticket, Code> prepare(Grant grant,
                                                     plugin_service::Description reply) {
        if (grant.provider.empty() || grant.provider != reply.provider)
            return Code::unauthorized;
        if (state_ != State::Open)
            return Code::busy;
        if (grant.expected != active_.generation || grant.attachment <= last_attachment_ ||
            reply.attachment != grant.attachment)
            return Code::stale;
        last_attachment_ = grant.attachment;
        if (!active_.provider.empty() && grant.provider != active_.provider)
            return Code::conflict;
        if (!contract_.matches(reply.direct))
            return Code::incompatible;
        auto attachment = grant.attachment;
        return fence({transfer::move(grant).provider, 0, attachment});
    }
    [[nodiscard]] std::variant<Ticket, Code> restore(Ticket expected) {
        if (state_ != State::Open)
            return Code::busy;
        if (expected != active_.generation || !active_.attachment)
            return Code::stale;
        return fence({});
    }
    [[nodiscard]] Code reject(Ticket receipt) noexcept {
        if (!receipt || !candidate_ || receipt != candidate_->generation)
            return Code::stale;
        if (!step(Event::Reject))
            return Code::illegal;
        candidate_.reset();
        return Code::ok;
    }
    [[nodiscard]] Code idle(plugin_service::IdleReceipt receipt) noexcept {
        if (receipt.attachment != active_.attachment || !receipt.ticket || !candidate_ ||
            receipt.ticket != candidate_->generation)
            return Code::stale;
        if (state_ != State::Fenced)
            return Code::illegal;
        if (receipt.busy)
            return reject(receipt.ticket) == Code::ok ? Code::busy : Code::illegal;
        return step(Event::Idle) ? Code::ok : Code::illegal;
    }
    [[nodiscard]] Code commit(Ticket receipt) noexcept {
        if (!receipt || !candidate_ || receipt != candidate_->generation)
            return Code::stale;
        if (!step(Event::Commit))
            return Code::illegal;
        lease::access::make_rw(active_).assign(std::exchange(candidate_, std::nullopt).value());
        return Code::ok;
    }
};
}
