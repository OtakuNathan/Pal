#include "profile_codec.hpp"
#include "../persistence/legacy_display.hpp"
namespace pal::native_v1::identity {
using persistence::legacy_display::Kind;
std::optional<Snapshot> decode_profiles(Rows rows) {
    Snapshot out;
    if (rows.persona) {
        auto row = std::move(*rows.persona);
        Persona person{std::move(row.id),   std::move(row.name), std::move(row.language),
                       std::move(row.vibe), std::move(row.tone), {}};
        if (row.policy_json) {
            auto value = persistence::legacy_display::parse(*row.policy_json);
            if (!value)
                return {};
            if (value->kind == Kind::array) {
                for (auto& item : value->children) {
                    if (item.kind != Kind::string)
                        return {};
                    person.policies.push_back(std::move(item.text));
                }
            } else if (value->kind != Kind::constant || value->text != "None")
                return {};
        }
        out.persona = std::move(person);
    }
    if (rows.preferences) {
        auto row = std::move(*rows.preferences);
        Preferences prefs{std::move(row.id), std::move(row.style), std::move(row.timezone), {}};
        if (row.preferences_json) {
            auto value = persistence::legacy_display::parse(*row.preferences_json);
            if (!value)
                return {};
            if (value->kind == Kind::object) {
                for (std::size_t i = 0; i < value->children.size(); ++i) {
                    auto const& item = value->children[i];
                    auto display = persistence::legacy_display::render(item, *row.preferences_json);
                    if (!display)
                        return {};
                    prefs.entries.push_back(
                        {std::move(value->keys[i]),
                         row.preferences_json->substr(item.first, item.last - item.first),
                         std::move(*display)});
                }
            } else if (value->kind != Kind::constant || value->text != "None")
                return {};
        }
        out.preferences = std::move(prefs);
    }
    return out;
}
}
