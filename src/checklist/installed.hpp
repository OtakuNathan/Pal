#pragma once
#include "../config/plugin_roster.hpp"
#include <span>
#include <pal_native/read_range.hpp>
#include <optional>

namespace pal::native_v1::checklist {
inline bool requested(std::span<config::plugins::Preference const> preferences) {
    return read_range::any(preferences.begin(), preferences.end(), [](auto const* entry) {
        return entry->id == "checklist" && entry->enabled == true;
    });
}
// Legacy checkpoint admission is distinct from the live tool generation.
// A retained third-party declaration cannot assume ownership of this slot.
inline std::optional<bool> installed(std::span<config::plugins::RosterRow const> rows,
                                     bool required) {
    bool present = false;
    for (auto row = rows.begin(); row != rows.end(); ++row) {
        auto const* declaration = &row->manifest;
        if (!row->enabled || row->removal_pending ||
            (declaration->id != "checklist" && declaration->module != "checklist"))
            continue;
        if (declaration->source != config::plugins::Source::first_party ||
            declaration->id != "checklist" || declaration->module != "checklist" ||
            declaration->version != "1.0.0" || !declaration->requires_plugins.empty() ||
            !declaration->requires_ports.empty() || !declaration->channel_types.empty() ||
            declaration->native_memory || present)
            return {};
        present = true;
    }
    if (required && !present)
        return {};
    return present;
}
}
