#pragma once
#include "../config/plugin_roster.hpp"
#include <algorithm>
#include <optional>

namespace pal::native_v1::checklist {
inline bool requested(config::plugins::Snapshot const& desired) {
    return std::ranges::any_of(desired.preferences, [](auto const& entry) {
        return entry.id == "checklist" && entry.enabled == true;
    });
}
// Legacy checkpoint admission is distinct from the live tool generation.
// A retained third-party declaration cannot assume ownership of this slot.
inline std::optional<bool> installed(config::plugins::Roster const& roster, bool required) {
    bool present = false;
    for (auto const& row : roster.rows) {
        auto const& declaration = row.manifest;
        if (!row.enabled || row.removal_pending ||
            (declaration.id != "checklist" && declaration.module != "checklist"))
            continue;
        if (declaration.source != config::plugins::Source::first_party ||
            declaration.id != "checklist" || declaration.module != "checklist" ||
            declaration.version != "1.0.0" || !declaration.requires_plugins.empty() ||
            !declaration.requires_ports.empty() || !declaration.channel_types.empty() ||
            declaration.native_memory || present)
            return {};
        present = true;
    }
    if (required && !present)
        return {};
    return present;
}
}
