#include "plugin_data_lane.hpp"
#include <cassert>
#include <unistd.h>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin data fixture requires no exceptions
#endif
namespace d = pal::native_v1::config::plugin_data;
int main() {
  char path[] = "/tmp/pal-plugin-data-XXXXXX";
  auto fd = mkstemp(path);
  assert(fd >= 0 && close(fd) == 0);
  sqlite3* raw = nullptr;
  assert(sqlite3_open(path, &raw) == SQLITE_OK);
  assert(
      sqlite3_exec(raw,
                   "CREATE TABLE plugin_bundles(plugin_id TEXT PRIMARY KEY,entrypoint TEXT NOT NULL,version TEXT NOT NULL,"
                   "filesystem_path TEXT NOT NULL,enabled INTEGER NOT NULL,attached INTEGER NOT NULL,config_blob TEXT NOT NULL,last_load_status TEXT NOT NULL,"
                   "last_error TEXT,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);"
                   "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);",
                   nullptr, nullptr, nullptr) == SQLITE_OK);
  {
    d::Lane lane(path);
    assert(lane.status().ok());
    auto result = lane.apply(d::Discover{"fixture", "unresolved", "v1", "local-record", "t1", false});
    assert(result.status.ok() && result.status.extent == d::Extent::committed && result.rows.size() == 1);
    assert(!result.rows[0].enabled && !result.rows[0].attached && result.rows[0].config == "{}");
    result = lane.apply(d::Config{"fixture", "t2", R"({"opaque":123456789012345678901234567890,"label":"中文"})"});
    assert(result.status.ok() && result.rows[0].config.find("123456789012345678901234567890") != std::string::npos);
    auto config = result.rows[0].config;
    result = lane.apply(d::LoadStatus{"fixture", "t3", "fixture_error", "bounded diagnostic"});
    assert(result.status.ok() && result.rows[0].error == "bounded diagnostic");
    result = lane.apply(d::Discover{"fixture", "new-record", "v2", "local-record", "t4", true});
    assert(result.status.ok() && result.rows[0].created == "t1" && !result.rows[0].enabled && result.rows[0].config == config &&
           result.rows[0].load_status == "fixture_error" && result.rows[0].error == "bounded diagnostic");
    assert(lane.apply(d::List{true}).rows.empty());
    result = lane.apply(d::Enabled{"fixture", "t5", true});
    assert(result.status.ok() && result.rows[0].enabled);
    result = lane.apply(d::Attached{"fixture", "t6", true});
    assert(result.status.ok() && result.rows[0].attached && result.rows[0].load_status == "attached");
    result = lane.apply(d::Enabled{"fixture", "t7", false});
    assert(result.status.ok() && !result.rows[0].enabled && result.rows[0].attached && result.rows[0].load_status == "disabled");
    // A malformed post-update row cannot become a committed success.
    assert(sqlite3_exec(
               raw,
               "CREATE TRIGGER bad_config AFTER UPDATE ON plugin_bundles BEGIN UPDATE plugin_bundles SET config_blob='[]' WHERE plugin_id=NEW.plugin_id; END",
               nullptr, nullptr, nullptr) == SQLITE_OK);
    result = lane.apply(d::Attached{"fixture", "t8", false});
    assert(!result.status.ok() && result.status.extent == d::Extent::rolled_back);
    assert(sqlite3_exec(raw, "DROP TRIGGER bad_config", nullptr, nullptr, nullptr) == SQLITE_OK);
    result = lane.apply(d::Get{"fixture"});
    assert(result.status.ok() && result.rows[0].attached && result.rows[0].config == config && result.rows[0].updated == "t7");
    assert(lane.apply(d::PreferenceSet{"plugin.retained:fixture", "t9", config}).status.ok());
    result = lane.apply(d::PreferenceGet{"plugin.retained:fixture"});
    assert(result.status.ok() && result.preference == config);
    assert(!lane.apply(d::PreferenceGet{"unrelated-setting"}).status.ok());
    assert(lane.apply(d::PreferenceDelete{"plugin.retained:fixture"}).status.ok());
    assert(!lane.apply(d::PreferenceGet{"plugin.retained:fixture"}).preference);
    assert(lane.apply(d::Remove{"fixture"}).status.ok());
    assert(lane.apply(d::List{false}).rows.empty());
  }
  assert(sqlite3_close(raw) == SQLITE_OK);
  assert(unlink(path) == 0);
  d::Lane absent(path);
  assert(!absent.status().ok() && access(path, F_OK) != 0);
}
