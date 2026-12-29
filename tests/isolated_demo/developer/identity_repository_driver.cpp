#include "repository_lane.hpp"
#include "service.hpp"
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Identity repository must compile without exceptions
#endif
using namespace pal::native_v1::identity;
int main() {
    char path[] = "/tmp/pal-identity-XXXXXX";
    auto fd = mkstemp(path);
    if (fd < 0)
        return 1;
    close(fd);
    struct Cleanup {
        char const* path;
        ~Cleanup() {
            unlink(path);
        }
    } cleanup{path};
    sqlite3* raw = nullptr;
    auto result = sqlite3_open(path, &raw);
    pal::native_v1::sqlite::Database db(raw);
    if (result != SQLITE_OK)
        return 2;
    if (sqlite3_exec(
            db.get(),
            "CREATE TABLE pal_personas(persona_id TEXT PRIMARY KEY,display_name TEXT NOT NULL,language TEXT NOT NULL,vibe TEXT,tone TEXT,"
            "core_policy TEXT NOT NULL,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);"
            "CREATE TABLE user_preferences(preference_id TEXT PRIMARY KEY,style_preference TEXT,timezone TEXT,preferences_blob TEXT NOT NULL,"
            "created_at TEXT NOT NULL,updated_at TEXT NOT NULL);",
            nullptr, nullptr, nullptr) != SQLITE_OK)
        return 3;
    {
        RepositoryLane lane(path);
        if (!lane.status())
            return 4;
        auto empty = lane.apply(ReadIdentity{});
        if (!empty || empty.rows.persona || empty.rows.preferences)
            return 5;
        if (lane.apply(EnsureDefaults{"initial"}).extent != StorageExtent::committed)
            return 6;
        auto current = lane.apply(ReadIdentity{});
        if (!current || !current.rows.persona || !current.rows.preferences ||
            current.rows.persona->name != "Pal" ||
            current.rows.preferences->timezone != "Asia/Shanghai")
            return 7;
        if (sqlite3_exec(
                db.get(),
                "UPDATE user_preferences SET preferences_blob='{\"large\":123456789012345678901}'",
                nullptr, nullptr, nullptr) != SQLITE_OK)
            return 8;
        if (lane.apply(UpdateTimezone{std::string("UTC"), "updated"}).extent !=
            StorageExtent::committed)
            return 9;
        current = lane.apply(ReadIdentity{});
        if (!current || current.rows.preferences->timezone != "UTC" ||
            current.rows.preferences->preferences_json != "{\"large\":123456789012345678901}")
            return 10;
        if (sqlite3_exec(
                db.get(),
                "DELETE FROM pal_personas; DELETE FROM user_preferences;"
                "CREATE TRIGGER refuse_identity BEFORE INSERT ON user_preferences BEGIN SELECT RAISE(ABORT,'fixture'); END;",
                nullptr, nullptr, nullptr) != SQLITE_OK)
            return 11;
        auto refused = lane.apply(EnsureDefaults{"failed"});
        if (refused.code != StorageCode::storage || refused.extent != StorageExtent::not_applied)
            return 12;
        empty = lane.apply(ReadIdentity{});
        if (!empty || empty.rows.persona || empty.rows.preferences)
            return 13;
    }
    if (sqlite3_exec(db.get(), "DROP TRIGGER refuse_identity", nullptr, nullptr, nullptr) !=
        SQLITE_OK)
        return 14;
    {
        IdentityLane<ResidentIdentityOwner> lane(path);
        if (!lane.status())
            return 15;
        auto empty = lane.apply(ServiceCommand(ReadProjection{}));
        if (!empty.storage || empty.snapshot.persona || empty.snapshot.preferences)
            return 16;
        auto seeded = lane.apply(ServiceCommand(EnsureDefaults{"seed"}));
        if (!seeded.storage || seeded.storage.extent != StorageExtent::committed ||
            !seeded.snapshot.persona || !seeded.snapshot.preferences)
            return 17;
        if (sqlite3_exec(
                db.get(),
                "UPDATE user_preferences SET preferences_blob='{\"large\":123456789012345678901,\"nested\":[true,null,\"中\"]}'",
                nullptr, nullptr, nullptr) != SQLITE_OK)
            return 18;
        auto updated = lane.apply(ServiceCommand(UpdateTimezone{std::string("UTC"), "updated"}));
        if (!updated.storage || updated.storage.extent != StorageExtent::committed ||
            updated.snapshot.preferences->timezone != "UTC")
            return 19;
        auto prompt = lane.apply(ServiceCommand(PromptSelection{"pinned", false}));
        if (!prompt.storage || prompt.prompt.system != "pinned" ||
            prompt.prompt.developer.find("large: 123456789012345678901") == std::string::npos ||
            prompt.prompt.developer.find("nested: [True, None, '中']") == std::string::npos)
            return 20;
        if (sqlite3_exec(db.get(), "UPDATE user_preferences SET preferences_blob='invalid'",
                         nullptr, nullptr, nullptr) != SQLITE_OK)
            return 21;
        auto invalid = lane.apply(ServiceCommand(RefreshIdentity{}));
        if (invalid.storage.code != StorageCode::invalid ||
            invalid.storage.extent != StorageExtent::not_applied)
            return 22;
        auto stable = lane.apply(ServiceCommand(PromptSelection{"pinned", false}));
        if (!stable.storage || stable.prompt.developer != prompt.prompt.developer)
            return 23;
        auto committed =
            lane.apply(ServiceCommand(UpdateTimezone{std::string("Europe/London"), "committed"}));
        if (committed.storage.code != StorageCode::invalid ||
            committed.storage.extent != StorageExtent::committed)
            return 24;
        if (sqlite3_exec(db.get(), "UPDATE user_preferences SET preferences_blob='{}'", nullptr,
                         nullptr, nullptr) != SQLITE_OK)
            return 25;
        auto repaired = lane.apply(ServiceCommand(RefreshIdentity{}));
        if (!repaired.storage || repaired.snapshot.preferences->timezone != "Europe/London")
            return 26;
    }
    {
        ResidentIdentityOwner cold;
        if (!cold.configure(path, Access::read_only))
            return 27;
        auto initial = cold.apply(ReadProjection{});
        if (!initial.storage || !initial.snapshot.persona || !initial.snapshot.preferences ||
            initial.snapshot.preferences->timezone != "Europe/London")
            return 28;
        auto refused = cold.apply(UpdateTimezone{std::string("UTC"), "read-only"});
        if (refused.storage.code != StorageCode::invalid ||
            refused.storage.extent != StorageExtent::not_applied)
            return 29;
        auto defaults = cold.apply(EnsureDefaults{"read-only"});
        if (defaults.storage.code != StorageCode::invalid ||
            defaults.storage.extent != StorageExtent::not_applied)
            return 30;
        auto stable = cold.apply(RefreshIdentity{});
        if (!stable.storage || stable.snapshot.preferences->timezone != "Europe/London")
            return 31;
        if (sqlite3_exec(db.get(), "UPDATE user_preferences SET timezone='UTC'", nullptr, nullptr,
                         nullptr) != SQLITE_OK)
            return 32;
        auto updated = cold.apply(RefreshIdentity{});
        if (!updated.storage || updated.snapshot.preferences->timezone != "UTC")
            return 33;
    }
}
