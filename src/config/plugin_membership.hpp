#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>
#define SM_DEF "plugin_membership_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_membership {
using Phase = jacquard::PluginMembershipPhase;
using Kind = Phase::State;
using Event = Phase::Event;
enum class Code { ok, invalid, occupied, stale, exhausted, unavailable, cleanup_pending };
struct Entry {
    std::string id;
    Kind kind = Kind::Vacant;
    std::uint64_t ticket = 0, generation = 0, payload = 0;
};
struct Claim {
    std::string id;
    Kind kind;
    std::uint64_t payload;
};
struct Release {
    std::string id;
    Kind kind;
    std::uint64_t ticket;
    bool cleanup_joined;
};
struct Receipt {
    Code code = Code::ok;
    Kind kind = Kind::Vacant;
    std::uint64_t ticket = 0, generation = 0, payload = 0;
};
struct View {
    Code code = Code::ok;
    std::vector<Entry> rows;
};
inline constexpr std::optional<Kind> target(Kind from, Event event) noexcept {
    auto edges = Phase::Tab::kEdges;
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == from && edges[i].event == event)
            return edges[i].to;
    return {};
}
inline Receipt receipt(Code code, Entry const& entry) noexcept {
    return {code, entry.kind, entry.ticket, entry.generation, entry.payload};
}
// One ordered membership authority. Payload tokens identify opaque language
// bindings only; they never carry callback identity or execution authority.
// The current Portal boundary serializes calls under the owning interpreter.
class Owner final {
    std::vector<Entry> rows_;
    std::uint64_t next_ticket_ = 1, next_generation_ = 1;

  public:
    [[nodiscard]] Receipt lookup(std::string id) const {
        auto found = std::ranges::find(rows_, id, &Entry::id);
        return found == rows_.end() ? Receipt{} : receipt(Code::ok, *found);
    }
    [[nodiscard]] View read() const {
        return {Code::ok, rows_};
    }
    [[nodiscard]] Receipt claim(Claim value) {
        if (value.id.empty() || value.id.find('\0') != value.id.npos || !value.payload ||
            (value.kind != Kind::Generation && value.kind != Kind::Rollback))
            return {Code::invalid};
        auto found = std::ranges::find(rows_, value.id, &Entry::id);
        if (found != rows_.end())
            return receipt(Code::occupied, *found);
        if (std::ranges::find(rows_, value.payload, &Entry::payload) != rows_.end())
            return {Code::invalid};
        auto event = value.kind == Kind::Generation ? Event::ClaimGeneration : Event::ClaimRollback;
        if (target(Kind::Vacant, event) != value.kind)
            return {Code::invalid};
        if (next_ticket_ == std::numeric_limits<std::uint64_t>::max() ||
            (value.kind == Kind::Generation &&
             next_generation_ == std::numeric_limits<std::uint64_t>::max()))
            return {Code::exhausted};
        auto generation = value.kind == Kind::Generation ? next_generation_++ : 0;
        rows_.push_back(
            {std::move(value.id), value.kind, next_ticket_++, generation, value.payload});
        return receipt(Code::ok, rows_.back());
    }
    [[nodiscard]] Receipt release(Release value) {
        if (value.kind != Kind::Generation && value.kind != Kind::Rollback)
            return {Code::invalid};
        auto found = std::ranges::find(rows_, value.id, &Entry::id);
        if (found == rows_.end())
            return {Code::stale};
        if (found->kind != value.kind || !value.ticket || found->ticket != value.ticket)
            return receipt(Code::stale, *found);
        if (!value.cleanup_joined)
            return receipt(Code::cleanup_pending, *found);
        auto event =
            value.kind == Kind::Generation ? Event::ReleaseGeneration : Event::ReleaseRollback;
        if (target(found->kind, event) != Kind::Vacant)
            return receipt(Code::invalid, *found);
        auto result = receipt(Code::ok, *found);
        rows_.erase(found);
        return result;
    }
};
}
