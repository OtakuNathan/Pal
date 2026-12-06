#include "repository_lane.hpp"
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Identity repository must compile without exceptions
#endif
using namespace pal::native_v1::identity;
int main() {
  char path[] = "/tmp/pal-identity-XXXXXX";
  auto fd = mkstemp(path);
  if(fd < 0) return 1;
  close(fd);
  struct Cleanup {
    char const* path;
    ~Cleanup() { unlink(path); }
  } cleanup{path};
  sqlite3* raw = nullptr;
  auto result = sqlite3_open(path, &raw);
  pal::native_v1::sqlite::Database db(raw);
  if(result != SQLITE_OK) return 2;
  if(sqlite3_exec(db.get(),
                  "CREATE TABLE pal_personas(persona_id TEXT PRIMARY KEY,display_name TEXT NOT NULL,language TEXT NOT NULL,vibe TEXT,tone TEXT,"
                  "core_policy TEXT NOT NULL,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);"
                  "CREATE TABLE user_preferences(preference_id TEXT PRIMARY KEY,style_preference TEXT,timezone TEXT,preferences_blob TEXT NOT NULL,"
                  "created_at TEXT NOT NULL,updated_at TEXT NOT NULL);",
                  nullptr, nullptr, nullptr) != SQLITE_OK)
    return 3;
  {
    RepositoryLane lane(path);
    if(!lane.status()) return 4;
    auto empty = lane.apply(ReadIdentity{});
    if(!empty || empty.rows.persona || empty.rows.preferences) return 5;
    if(lane.apply(EnsureDefaults{"initial"}).extent != StorageExtent::committed) return 6;
    auto current = lane.apply(ReadIdentity{});
    if(!current || !current.rows.persona || !current.rows.preferences || current.rows.persona->name != "Pal" ||
       current.rows.preferences->timezone != "Asia/Shanghai")
      return 7;
    if(sqlite3_exec(db.get(), "UPDATE user_preferences SET preferences_blob='{\"large\":123456789012345678901}'", nullptr, nullptr, nullptr) != SQLITE_OK)
      return 8;
    if(lane.apply(UpdateTimezone{std::string("UTC"), "updated"}).extent != StorageExtent::committed) return 9;
    current = lane.apply(ReadIdentity{});
    if(!current || current.rows.preferences->timezone != "UTC" || current.rows.preferences->preferences_json != "{\"large\":123456789012345678901}") return 10;
    if(sqlite3_exec(db.get(),
                    "DELETE FROM pal_personas; DELETE FROM user_preferences;"
                    "CREATE TRIGGER refuse_identity BEFORE INSERT ON user_preferences BEGIN SELECT RAISE(ABORT,'fixture'); END;",
                    nullptr, nullptr, nullptr) != SQLITE_OK)
      return 11;
    auto refused = lane.apply(EnsureDefaults{"failed"});
    if(refused.code != StorageCode::storage || refused.extent != StorageExtent::not_applied) return 12;
    empty = lane.apply(ReadIdentity{});
    if(!empty || empty.rows.persona || empty.rows.preferences) return 13;
  }
}
