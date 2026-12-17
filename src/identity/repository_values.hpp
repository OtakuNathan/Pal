#pragma once
#include <optional>
#include <string>
#include <variant>

namespace pal::native_v1::identity {
struct PersonaRow {
    std::string id, name, language;
    std::optional<std::string> vibe, tone, policy_json;
};
struct PreferenceRow {
    std::string id;
    std::optional<std::string> style, timezone, preferences_json;
};
struct Rows {
    std::optional<PersonaRow> persona;
    std::optional<PreferenceRow> preferences;
};
enum class Access { read_only, read_write };
enum class StorageCode { ok, unavailable, invalid, storage, busy };
enum class StorageExtent { not_applied, committed, unknown };
struct StorageReply {
    StorageCode code = StorageCode::ok;
    int sqlite_code = 0, cleanup_code = 0;
    StorageExtent extent = StorageExtent::not_applied;
    Rows rows{};
    explicit operator bool() const noexcept {
        return code == StorageCode::ok;
    }
};
// Archive policy is a cold configuration read, separate from persona
// and prompt projection. A missing preference is an explicit absence.
struct ArchiveTimezoneRead {
    StorageReply storage;
    std::optional<std::string> timezone;
};
struct ReadIdentity {};
struct EnsureDefaults {
    std::string timestamp;
};
struct UpdateTimezone {
    std::optional<std::string> timezone;
    std::string timestamp;
};
using StorageCommand = std::variant<ReadIdentity, EnsureDefaults, UpdateTimezone>;
}
