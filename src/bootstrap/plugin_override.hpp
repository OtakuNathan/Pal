#pragma once
#include <pal_native/transfer.hpp>
#include <lease/lease.hpp>

#include "../config/plugin_switch.hpp"
#include "tool_facet.hpp"

namespace pal::native_v1::bootstrap {
// This value belongs to the Hub, never to a handler or the dispatch table.
// The original host declaration stays frozen for the entire resident lifetime.
class ProviderOverride final {
    using Slot = config::plugin_switch::Slot;
    using Code = config::plugin_switch::Code;
    using Ticket = config::plugin_switch::Ticket;
    std::optional<Slot> slot_;
    std::string id_;
    std::vector<std::string> direct_;

  public:
    bool owns(std::string_view id) const noexcept {
        return slot_ && id_ == id;
    }
    bool covers(std::string_view alias) const noexcept {
        return slot_ && std::ranges::find(direct_, alias) != direct_.end();
    }
    bool initialize(ToolFacetManifest::Extension offer, Ticket generation, bool enabled) {
        if (slot_ || offer.id.empty() || offer.direct.empty() || enabled != !offer.offered.empty())
            return false;
        auto contract = config::plugin_switch::Surface::read(std::exchange(offer.host, {}));
        if (!std::holds_alternative<config::plugin_switch::Surface>(contract))
            return false;
        slot_.emplace(std::get<config::plugin_switch::Surface>(transfer::move(contract)));
        id_.assign(std::exchange(offer.id, {}));
        lease::access::make_rw(direct_).assign(std::exchange(offer.direct, {}));
        if (!enabled)
            return true;
        auto token = prepare(generation, transfer::move(offer).offered, false);
        return token && commit(*token);
    }
    [[nodiscard]] std::optional<Ticket> prepare(Ticket generation, std::string offered, bool busy) {
        if (!slot_)
            return {};
        auto prior = slot_->binding();
        auto result = offered.empty() ? slot_->restore(prior.generation)
                                      : slot_->prepare({prior.generation, generation, id_},
                                                       {generation, id_, transfer::move(offered)});
        auto* token = std::get_if<Ticket>(&result);
        if (!token || slot_->idle({prior.attachment, *token, busy}) != Code::ok)
            return {};
        return *token;
    }
    [[nodiscard]] bool commit(Ticket ticket) noexcept {
        return slot_ && slot_->commit(ticket) == Code::ok;
    }
    [[nodiscard]] bool reject(Ticket ticket) noexcept {
        return slot_ && slot_->reject(ticket) == Code::ok;
    }
};
}
