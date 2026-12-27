#pragma once
#include "../include/pal_native/transfer.hpp"
#include "hub_lifecycle.hpp"
#include <algorithm>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace pal::native_v1::channel {
// Physical identity and lifecycle authority only. There are no transport,
// provider callbacks, send operations or credentials in this owner.
struct HubIdentity {
    std::string endpoint, provider, kind, binding;
};
struct HubPin {
    std::string endpoint;
    std::uint64_t mount = 0;
    friend bool operator==(HubPin, HubPin) = default;
};
struct HubDirectoryRow {
    HubIdentity identity;
    HubPin pin;
    HubReceipt lifecycle;
    std::string diagnostic;
    auto order_key() const noexcept {
        return std::pair{std::string_view(identity.kind), std::string_view(identity.endpoint)};
    }
};
struct HubDirectoryReceipt {
    HubCode code = HubCode::ok;
    std::optional<HubDirectoryRow> row{};
    bool created = false;
};
// Only an explicitly requested local endpoint exposes its public socket path.
struct SocketObservation {
    std::string path;
    std::size_t sessions{}, inbox{}, outbox{};
    bool listening{};
};
struct EndpointDetails {
    HubSnapshot lifecycle;
    std::uint64_t epoch{};
    std::optional<SocketObservation> socket{};
    bool diagnostic_present{};
};
// The inventory never carries provider settings or reply targets.
struct EndpointObservation {
    std::string id, provider, kind;
    bool attached{}, published{}, has_destination{};
    std::optional<bool> paired{};
    std::optional<EndpointDetails> details{};
    bool accepts = true, recovery = false;
};
struct HubObservation {
    HubCode code;
    std::vector<EndpointObservation> rows{};
};
struct HubDirectoryView {
    HubCode code = HubCode::ok;
    std::vector<HubDirectoryRow> rows{};
    std::optional<HubPin> recovery{};
};
struct HubDirectoryPrepare {
    HubPin pin;
    HubPrepare action;
};
struct HubDirectorySettle {
    HubPin pin;
    HubSettle settlement;
};
struct HubDirectoryIdentityUpdate {
    HubPin pin;
    std::string provider, kind, binding;
};
struct HubDiagnostic {
    HubPin pin;
    std::string text;
};
class HubDirectory final {
    struct Entry {
        HubIdentity identity;
        const std::uint64_t mount;
        HubOwner lifecycle;
        std::string diagnostic;
        Entry(HubIdentity value, std::uint64_t token)
            : identity(transfer::move(value)), mount(token) {}
        [[nodiscard]] HubDirectoryRow view() const {
            return {identity, {identity.endpoint, mount}, lifecycle.read(), diagnostic};
        }
    };
    const ThreadAffinity thread_{};
    std::map<std::string, Entry, std::less<>> rows_;
    std::optional<HubPin> recovery_;
    std::uint64_t next_ = 1;
    [[nodiscard]] bool on_owner() const noexcept {
        return thread_.here();
    }
    using Iterator = decltype(rows_)::iterator;
    bool recovery_pin(HubPin const* pin) const noexcept {
        return recovery_ && recovery_->mount == pin->mount && recovery_->endpoint == pin->endpoint;
    }
    [[nodiscard]] Iterator exact(std::string_view endpoint, std::uint64_t mount) {
        auto at = rows_.find(endpoint);
        return at != rows_.end() && at->second.mount == mount ? at : rows_.end();
    }
    [[nodiscard]] HubDirectoryReceipt settle(HubDirectorySettle input, bool commit) {
        if (!on_owner())
            return {HubCode::foreign_owner};
        auto at = exact(input.pin.endpoint, input.pin.mount);
        if (at == rows_.end())
            return {HubCode::stale};
        auto receipt = commit ? at->second.lifecycle.commit(input.settlement)
                              : at->second.lifecycle.abort(input.settlement);
        if (receipt.code != HubCode::ok)
            return {receipt.code};
        return {HubCode::ok, at->second.view()};
    }

  public:
    HubDirectory() = default;
    HubDirectory(HubDirectory const&) = delete;
    HubDirectory& operator=(HubDirectory const&) = delete;
    [[nodiscard]] HubDirectoryReceipt ensure(HubIdentity input) {
        if (!on_owner())
            return {HubCode::foreign_owner};
        if (input.endpoint.empty())
            return {HubCode::invalid_snapshot};
        auto at = rows_.find(input.endpoint);
        if (at != rows_.end())
            return update({{input.endpoint, at->second.mount},
                           std::exchange(input.provider, {}),
                           std::exchange(input.kind, {}),
                           std::exchange(input.binding, {})});
        if (!next_)
            return {HubCode::unavailable};
        auto key = input.endpoint;
        auto [created, inserted] =
            rows_.try_emplace(transfer::move(key), transfer::move(input), next_);
        if (!inserted)
            return {HubCode::unavailable};
        auto prepared = created->second.lifecycle.prepare({HubAction::Discover, true});
        if (prepared.code != HubCode::ok) {
            rows_.erase(created);
            return {prepared.code};
        }
        auto committed = created->second.lifecycle.commit({prepared.ticket, true});
        if (committed.code != HubCode::ok) {
            rows_.erase(created);
            return {committed.code};
        }
        ++next_;
        return {HubCode::ok, created->second.view(), true};
    }
    [[nodiscard]] HubDirectoryReceipt lookup(std::string endpoint) const {
        if (!on_owner())
            return {HubCode::foreign_owner};
        auto at = rows_.find(endpoint);
        return at == rows_.end() ? HubDirectoryReceipt{}
                                 : HubDirectoryReceipt{HubCode::ok, at->second.view()};
    }
    [[nodiscard]] HubDirectoryReceipt read(HubPin pin) const {
        if (!on_owner())
            return {HubCode::foreign_owner};
        auto at = rows_.find(pin.endpoint);
        if (at == rows_.end() || at->second.mount != pin.mount)
            return {HubCode::stale};
        return {HubCode::ok, at->second.view()};
    }
    // Observe an exact generation without copying the detached identity row.
    // The endpoint view is a synchronous, non-retained lookup key.
    [[nodiscard]] HubReceipt observe(std::string_view endpoint,
                                     std::uint64_t mount) const noexcept {
        if (!on_owner())
            return {HubCode::foreign_owner};
        auto at = rows_.find(endpoint);
        if (at == rows_.end() || at->second.mount != mount)
            return {HubCode::stale};
        return at->second.lifecycle.read();
    }
    [[nodiscard]] HubDirectoryView list(bool published_only) const {
        if (!on_owner())
            return {HubCode::foreign_owner};
        HubDirectoryView result{HubCode::ok, {}, recovery_};
        result.rows.reserve(rows_.size());
        for (auto entry = rows_.cbegin(); entry != rows_.cend(); ++entry) {
            auto row = entry->second.view();
            if (!published_only || row.lifecycle.value.published)
                result.rows.push_back(transfer::move(row));
        }
        std::ranges::sort(result.rows, {}, &HubDirectoryRow::order_key);
        return result;
    }
    [[nodiscard]] HubDirectoryReceipt prepare(HubDirectoryPrepare input) {
        if (!on_owner())
            return {HubCode::foreign_owner};
        auto at = exact(input.pin.endpoint, input.pin.mount);
        if (at == rows_.end())
            return {HubCode::stale};
        if (recovery_pin(&input.pin) && (input.action.action == HubAction::BeginRemove ||
                                         input.action.action == HubAction::RemoveComplete))
            return {HubCode::illegal_transition};
        auto receipt = at->second.lifecycle.prepare(input.action);
        if (receipt.code != HubCode::ok)
            return {receipt.code};
        return {HubCode::ok, at->second.view()};
    }
    [[nodiscard]] HubDirectoryReceipt commit(HubDirectorySettle input) {
        return settle(transfer::move(input), true);
    }
    [[nodiscard]] HubDirectoryReceipt abort(HubDirectorySettle input) {
        return settle(transfer::move(input), false);
    }
    [[nodiscard]] HubDirectoryReceipt update(HubDirectoryIdentityUpdate input) {
        if (!on_owner())
            return {HubCode::foreign_owner};
        auto at = exact(input.pin.endpoint, input.pin.mount);
        if (at == rows_.end())
            return {HubCode::stale};
        auto* identity = &at->second.identity;
        if (!input.provider.empty())
            identity->provider.assign(std::exchange(input.provider, {}));
        if (!input.kind.empty())
            identity->kind.assign(std::exchange(input.kind, {}));
        if (!input.binding.empty())
            identity->binding.assign(std::exchange(input.binding, {}));
        return {HubCode::ok, at->second.view()};
    }
    [[nodiscard]] HubDirectoryReceipt diagnostic(HubDiagnostic input) {
        if (!on_owner())
            return {HubCode::foreign_owner};
        auto at = exact(input.pin.endpoint, input.pin.mount);
        if (at == rows_.end())
            return {HubCode::stale};
        at->second.diagnostic.assign(std::exchange(input.text, {}));
        return {HubCode::ok, at->second.view()};
    }
    [[nodiscard]] HubDirectoryReceipt recovery(HubPin pin) {
        if (!on_owner())
            return {HubCode::foreign_owner};
        auto at = exact(pin.endpoint, pin.mount);
        if (at == rows_.end())
            return {HubCode::stale};
        auto receipt = at->second.lifecycle.read();
        if (receipt.ticket || !receipt.value.physical)
            return {HubCode::illegal_transition};
        recovery_.emplace(transfer::move(pin));
        return {HubCode::ok, at->second.view()};
    }
    [[nodiscard]] HubDirectoryReceipt erase(HubPin pin) {
        if (!on_owner())
            return {HubCode::foreign_owner};
        auto at = exact(pin.endpoint, pin.mount);
        if (at == rows_.end())
            return {HubCode::stale};
        auto receipt = at->second.lifecycle.read();
        if (recovery_pin(&pin) || receipt.ticket || receipt.value != HubSnapshot{})
            return {HubCode::illegal_transition};
        rows_.erase(at);
        return {};
    }
};
}
