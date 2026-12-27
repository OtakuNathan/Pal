#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "effort_settings.hpp"
#include <algorithm>

namespace pal::native_v1::model::settings {
// Passive selection record on the FF lane. External configuration may
// change the observed value, not the admitted endpoint. The existing
// Jacquard selection commit owns the handoff lifecycle.
class SelectionService {
    std::optional<SelectionView> current_;
    SelectionReceipt capture(Store* store, SelectionCapture query) {
        auto configured = store->read({{Kind::active, {}}});
        if (!configured)
            return {transfer::move(configured), current_};
        if (configured.value && !ir::valid_utf8(*configured.value))
            return {{Code::invalid}, current_};
        auto observed = detail::normalized_active(transfer::move(configured).value);
        if (!current_)
            current_.emplace(SelectionView{observed, observed, {}});
        else if (observed)
            current_->observed.emplace(*transfer::move(observed));
        else
            current_->observed.reset();
        auto active = current_->active ? std::ranges::find(query.entries, *current_->active,
                                                           &EffortQuery::endpoint)
                                       : query.entries.end();
        std::vector<std::optional<std::string>> levels(query.entries.size());
        auto active_index = static_cast<std::size_t>(active - query.entries.begin());
        // Resolve the active endpoint first. Other repairs follow inventory order.
        for (std::size_t pass = 0; pass <= query.entries.size(); ++pass) {
            if (pass && !query.inventory)
                break;
            auto index = pass ? pass - 1 : active_index;
            if (index == query.entries.size() || (pass && index == active_index))
                continue;
            auto result = resolve_effort(store, query.entries[index]);
            if (!result.storage)
                return {transfer::move(result).storage, *current_};
            if (!result.declaration_valid)
                return {{}, *current_, std::exchange(query.entries[index].endpoint, {})};
            if (result.effective)
                levels[index].emplace(*transfer::move(result).effective);
        }
        // Earlier default repairs can be committed on failure, but a partial
        // inventory must never publish a new effective effort snapshot.
        current_->effort.assign(active_index < levels.size() ? levels[active_index].value_or("")
                                                             : "");
        SelectionReceipt receipt{{}, *current_};
        if (query.inventory) {
            for (std::size_t i = 0; i < levels.size(); ++i)
                if (levels[i])
                    receipt.levels.push_back({std::exchange(query.entries[i].endpoint, {}),
                                              std::exchange(*levels[i], {})});
        }
        return receipt;
    }
    SelectionReceipt publish(SelectionPublication value) {
        if (!current_ || value.endpoint.empty() || detail::strip(value.endpoint) != value.endpoint)
            return {{Code::invalid}, current_};
        if (value.endpoint_changed) {
            current_->active.emplace(value.endpoint);
            current_->observed.emplace(value.endpoint);
        }
        if (current_->active == value.endpoint)
            current_->effort.assign(std::exchange(value.effort, {}));
        return {{}, *current_};
    }

  public:
    [[nodiscard]] std::optional<std::string> active() const {
        return current_ ? current_->active : std::nullopt;
    }
    [[nodiscard]] std::optional<SelectionView> snapshot() const {
        return current_;
    }
    [[nodiscard]] bool matches_observed(std::optional<std::string> expected) const noexcept {
        return current_ && current_->observed == expected;
    }
    // Only the host's authorized selection transaction calls this operation.
    SelectionReceipt commit(Store* store, Commit value) {
        if (!current_)
            return {{Code::invalid}};
        if (!matches_observed(value.expected_active))
            return {{Code::stale}, current_};
        // Prepare the next view before the durable CAS; after it commits there
        // is no second lane admission that could leave publication behind.
        SelectionView next{value.target, value.target, value.effort};
        auto storage = store->commit(transfer::move(value));
        if (storage && storage.extent == Extent::committed)
            current_.emplace(transfer::move(next));
        return {transfer::move(storage), current_};
    }

  private:
    SelectionReceipt write_effort(Store* store, Write value) {
        if (!current_ || value.key.kind != Kind::effort)
            return {{Code::invalid}, current_};
        auto effective = current_->active == value.key.endpoint ? value.value : current_->effort;
        auto storage = store->write(transfer::move(value));
        if (storage && storage.extent == Extent::committed)
            current_->effort.assign(transfer::move(effective));
        return {transfer::move(storage), current_};
    }

  public:
    SelectionReceipt apply(Store* store, SelectionCommand command) {
        return std::visit(
            [this, store](auto value) -> SelectionReceipt {
                using T = decltype(value);
                if constexpr (std::is_same_v<T, SelectionCapture>)
                    return capture(store, transfer::move(value));
                else if constexpr (std::is_same_v<T, SelectionPublication>)
                    return publish(transfer::move(value));
                else
                    return write_effort(store, transfer::move(value));
            },
            transfer::move(command));
    }
};
}
