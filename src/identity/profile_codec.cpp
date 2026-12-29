#include "profile_codec.hpp"
#include <utility>
#include "../persistence/legacy_display.hpp"
namespace pal::native_v1::identity {
using persistence::legacy_display::Kind;
std::optional<Snapshot> decode_profiles(Rows rows) {
    Snapshot out;
    if (rows.persona) {
        auto* row = &*rows.persona;
        Persona person{std::exchange(row->id, {}),       std::exchange(row->name, {}),
                       std::exchange(row->language, {}), std::exchange(row->vibe, {}),
                       std::exchange(row->tone, {}),     {}};
        if (row->policy_json) {
            auto value = persistence::legacy_display::parse(*row->policy_json);
            if (!value)
                return {};
            if (value->kind == Kind::array) {
                person.policies.reserve(value->children.size());
                for (auto item = value->children.begin(); item != value->children.end(); ++item) {
                    if (item->kind != Kind::string)
                        return {};
                    person.policies.push_back(std::exchange(item->text, {}));
                }
            } else if (value->kind != Kind::constant || value->text != "None")
                return {};
        }
        out.persona.emplace(transfer::move(person));
    }
    if (rows.preferences) {
        auto* row = &*rows.preferences;
        Preferences prefs{std::exchange(row->id, {}),
                          std::exchange(row->style, {}),
                          std::exchange(row->timezone, {}),
                          {}};
        if (row->preferences_json) {
            auto value = persistence::legacy_display::parse(*row->preferences_json);
            if (!value)
                return {};
            if (value->kind == Kind::object) {
                for (std::size_t i = 0; i < value->children.size(); ++i) {
                    auto const* item = &value->children[i];
                    auto display = item->render(*row->preferences_json);
                    if (!display)
                        return {};
                    prefs.entries.push_back(
                        {std::exchange(value->keys[i], {}),
                         row->preferences_json->substr(item->first, item->last - item->first),
                         *transfer::move(display)});
                }
            } else if (value->kind != Kind::constant || value->text != "None")
                return {};
        }
        out.preferences.emplace(transfer::move(prefs));
    }
    return out;
}
}
