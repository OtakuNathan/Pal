#pragma once
#include "sidecar_result.hpp"
#include "../execution/approval.hpp"

namespace pal::native_v1::bootstrap::sidecar_host {
// Only the successful opening of a physical endpoint publishes a presenter.
// A turn captures its exact mount before invoking a plugin.
struct Presenter {
    std::string session, ticket, endpoint, kind;
    Id attachment{};
    bool matches(std::optional<Presenter> current) const noexcept {
        return current && attachment == current->attachment && session == current->session &&
               ticket == current->ticket && endpoint == current->endpoint && kind == current->kind;
    }
};
struct PendingCard {
    Presenter display;
    Id serial;
};
using Consent = execution::Consent;
using Decide = Once<Consent>;
inline std::string_view decision_text(Consent result) noexcept {
    switch (result) {
    case Consent::approved:
        return "approved";
    case Consent::denied:
        return "denied";
    case Consent::expired:
        return "expired";
    case Consent::cancelled:
        return "cancelled";
    default:
        return "unavailable";
    }
}
inline Consent decision_body(std::string identity, transport::Response response) noexcept {
    auto* receipt = std::get_if<sidecar::Receipt>(&response);
    if (!receipt || !receipt->accepted)
        return Consent::unavailable;
    auto answer = Json::parse(receipt->body, nullptr, false);
    if (answer.is_array() && answer.size() == 2 && answer[0] == identity) {
        for (auto result :
             {Consent::approved, Consent::denied, Consent::expired, Consent::cancelled})
            if (answer[1] == decision_text(result))
                return result;
    }
    return Consent::unavailable;
}
}
