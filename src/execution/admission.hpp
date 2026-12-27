#pragma once
#include <map>
#include <optional>
#include <string>
#include <string_view>
namespace pal::native_v1::execution::admission {
// The plugin's local policy and human consent are independent obligations.
// These decisions have no mutable lifecycle. Approval owns single-use settlement.
enum class Consent { none, required, on_request };
enum class Decision { deny, dispatch, prompt, delegate };
inline std::optional<Consent> mode(std::string_view text) noexcept {
    if (text == "none")
        return Consent::none;
    if (text == "required")
        return Consent::required;
    if (text == "on_request")
        return Consent::on_request;
    return {};
}
struct Rule {
    std::string canonical, visibility;
    bool plugin_policy;
    Consent consent;
    bool restricted() const noexcept {
        return plugin_policy || consent != Consent::none;
    }
    Decision decide(bool declared, std::string_view selected, bool allowed) const noexcept {
        if (declared != plugin_policy || mode(selected) != consent || (plugin_policy && !allowed))
            return Decision::deny;
        switch (consent) {
        case Consent::none:
            return Decision::dispatch;
        case Consent::required:
            return Decision::prompt;
        case Consent::on_request:
            return Decision::delegate;
        }
        return Decision::deny;
    }
};
using Table = std::map<std::string, Rule>;
}
