#pragma once
#include "../include/pal_native/transfer.hpp"
#include <algorithm>
#include <cstddef>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pal::native_v1::identity {
struct Persona {
    std::string id, name, language;
    std::optional<std::string> vibe, tone;
    std::vector<std::string> policies;
};
// User-defined preference values are opaque to the resident. The cold
// repository adapter supplies their legacy value encoding and display text.
struct PreferenceEntry {
    std::string key, encoded_value, display;
};
struct Preferences {
    std::string id;
    std::optional<std::string> style, timezone;
    std::vector<PreferenceEntry> entries;
};
struct Snapshot {
    std::optional<Persona> persona;
    std::optional<Preferences> preferences;
};
struct PromptText {
    std::string system, developer;
};
struct PromptSelection {
    std::string pinned_system;
    bool refresh;
};
enum class PublishCode { ok, duplicate_preference, unsupported_version };

class ProjectionOwner {
    struct Publication {
        Snapshot snapshot;
        PromptText text;
    };
    std::optional<Publication> current_;
    unsigned version_;
    static void line(std::string* text, std::string_view prefix, std::string_view value) {
        if (!text->empty())
            text->push_back('\n');
        text->append(prefix);
        text->append(value);
    }

  public:
    ProjectionOwner() noexcept : ProjectionOwner(1) {}
    explicit ProjectionOwner(unsigned version) noexcept : version_(version) {}
    // One cold publish prepares all derived text before replacing the owner.
    // No database object or runtime-specific borrow escapes the converter.
    [[nodiscard]] PublishCode publish(Snapshot next) {
        if (version_ != 1)
            return PublishCode::unsupported_version;
        PromptText text;
        if (next.persona) {
            auto const* persona = &*next.persona;
            line(&text.system, "You are ", persona->name + ", a persistent personal AI assistant.");
            bool first = true;
            for (std::string_view policy : persona->policies) {
                if (policy == "Never fabricate facts, memory, or runtime state." ||
                    policy == "If completion is uncertain, treat it as unconfirmed." ||
                    policy == "Verify before claiming success or repeating an action.")
                    continue;
                if (first)
                    text.system += "\n";
                first = false;
                line(&text.system, "- ", policy);
            }
            line(&text.developer, "Language: ", persona->language);
            if (persona->vibe && !persona->vibe->empty())
                line(&text.developer, "Personality: ", *persona->vibe);
            if (persona->tone && !persona->tone->empty())
                line(&text.developer, "Tone: ", *persona->tone);
            if (next.preferences && next.preferences->style && !next.preferences->style->empty())
                line(&text.developer, "Communication style: ", *next.preferences->style);
        }
        if (next.preferences) {
            auto const* preferences = &*next.preferences;
            if (preferences->timezone && !preferences->timezone->empty())
                line(&text.developer, "Timezone: ", *preferences->timezone);
            auto const* entries = &preferences->entries;
            if (!entries->empty()) {
                if (!text.developer.empty())
                    text.developer += "\n";
                line(&text.developer, "User preferences:", "");
                std::vector<std::size_t> order(entries->size());
                std::iota(order.begin(), order.end(), 0);
                std::sort(order.begin(), order.end(), [entries](auto a, auto b) {
                    return (*entries)[a].key < (*entries)[b].key;
                });
                std::optional<std::size_t> prior;
                for (auto i : order) {
                    auto const* entry = &(*entries)[i];
                    if (prior && (*entries)[*prior].key == entry->key)
                        return PublishCode::duplicate_preference;
                    prior.emplace(i);
                    if (!entry->display.empty()) {
                        line(&text.developer, "- ", entry->key);
                        text.developer.append(": ");
                        text.developer.append(entry->display);
                    }
                }
            }
        }
        // Prepared values are moved into the resident owner once. The stored
        // display is derived once rather than rendered for every prompt.
        current_.emplace(Publication{transfer::move(next), transfer::move(text)});
        return PublishCode::ok;
    }
    bool ready() const noexcept {
        return current_.has_value();
    }
    [[nodiscard]] Snapshot read() const {
        return current_ ? current_->snapshot : Snapshot{};
    }
    [[nodiscard]] PromptText prompt(PromptSelection selection) const {
        if (selection.refresh)
            return current_ ? current_->text : PromptText{};
        if (!current_)
            return {transfer::move(selection).pinned_system, {}};
        return {transfer::move(selection).pinned_system, current_->text.developer};
    }
};
}
