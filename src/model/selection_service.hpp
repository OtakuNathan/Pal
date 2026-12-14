#pragma once
#include "effort_settings.hpp"
#include <algorithm>

namespace pal::native_v1::model::settings {
// Passive selection record on the FF lane. External configuration may
// change the observed value, not the admitted endpoint. The existing
// Jacquard selection commit owns the handoff lifecycle.
class SelectionService {
    std::optional<SelectionView> current_;
    SelectionReceipt capture(Store& store, SelectionCapture query) {
        auto configured = store.read({{Kind::active, {}}});
        if (!configured)
            return {std::move(configured), current_};
        if (configured.value && !ir::valid_utf8(*configured.value))
            return {{Code::invalid}, current_};
        auto observed = detail::normalized_active(std::move(configured.value));
        if (!current_)
            current_.emplace(SelectionView{observed, observed, {}});
        else
            current_->observed = std::move(observed);
        auto active =
            std::find_if(query.entries.begin(), query.entries.end(),
                         [this](auto const& item) { return current_->active == item.endpoint; });
        std::vector<std::optional<std::string>> levels(query.entries.size());
        auto resolve = [&](std::size_t index) -> std::optional<SelectionReceipt> {
            auto result = resolve_effort(store, query.entries[index]);
            if (!result.storage)
                return SelectionReceipt{std::move(result.storage), *current_};
            if (!result.declaration_valid)
                return SelectionReceipt{{}, *current_, query.entries[index].endpoint};
            levels[index] = std::move(result.effective);
            return {};
        };
        auto active_index = static_cast<std::size_t>(active - query.entries.begin());
        if (active != query.entries.end()) {
            if (auto error = resolve(active_index))
                return std::move(*error);
        }
        if (query.inventory) {
            for (std::size_t i = 0; i < query.entries.size(); ++i) {
                if (i != active_index)
                    if (auto error = resolve(i))
                        return std::move(*error);
            }
        }
        // Earlier default repairs can be committed on failure, but a partial
        // inventory must never publish a new effective effort snapshot.
        current_->effort = active_index < levels.size() ? levels[active_index].value_or("") : "";
        SelectionReceipt receipt{{}, *current_};
        if (query.inventory) {
            for (std::size_t i = 0; i < levels.size(); ++i)
                if (levels[i])
                    receipt.levels.push_back(
                        {std::move(query.entries[i].endpoint), std::move(*levels[i])});
        }
        return receipt;
    }
    SelectionReceipt publish(SelectionPublication value) {
        if (!current_ || value.endpoint.empty() || detail::strip(value.endpoint) != value.endpoint)
            return {{Code::invalid}, current_};
        if (value.endpoint_changed) {
            current_->active = value.endpoint;
            current_->observed = value.endpoint;
        }
        if (current_->active == value.endpoint)
            current_->effort = std::move(value.effort);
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
    SelectionReceipt commit(Store& store, Commit value) {
        if (!current_)
            return {{Code::invalid}};
        if (!matches_observed(value.expected_active))
            return {{Code::stale}, current_};
        // Prepare the next view before the durable CAS; after it commits there
        // is no second lane admission that could leave publication behind.
        SelectionView next{value.target, value.target, value.effort};
        auto storage = store.commit(std::move(value));
        if (storage && storage.extent == Extent::committed)
            current_ = std::move(next);
        return {std::move(storage), current_};
    }

  private:
    SelectionReceipt write_effort(Store& store, Write value) {
        if (!current_ || value.key.kind != Kind::effort)
            return {{Code::invalid}, current_};
        auto effective = current_->active == value.key.endpoint ? value.value : current_->effort;
        auto storage = store.write(std::move(value));
        if (storage && storage.extent == Extent::committed)
            current_->effort = std::move(effective);
        return {std::move(storage), current_};
    }

  public:
    SelectionReceipt apply(Store& store, SelectionCommand command) {
        return std::visit(
            [&](auto value) -> SelectionReceipt {
                using T = decltype(value);
                if constexpr (std::is_same_v<T, SelectionCapture>)
                    return capture(store, std::move(value));
                else if constexpr (std::is_same_v<T, SelectionPublication>)
                    return publish(std::move(value));
                else
                    return write_effort(store, std::move(value));
            },
            std::move(command));
    }
};
}
