#include "settings_store.hpp"
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Settings store must compile without exceptions
#endif
using namespace pal::native_v1::model::settings;
int main() {
  char filename[] = "/tmp/pal-settings-test-XXXXXX";
  auto fd = mkstemp(filename);
  if(fd < 0) return 1;
  close(fd);
  struct Cleanup {
    char const* path;
    ~Cleanup() { unlink(path); }
  } cleanup{filename};
  sqlite3* raw = nullptr;
  auto opened = sqlite3_open(filename, &raw);
  detail::Database db(raw);
  if(opened != SQLITE_OK) return 2;
  if(sqlite3_exec(db.get(), "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL)", nullptr,
                  nullptr, nullptr) != SQLITE_OK)
    return 3;
  Store store;
  if(!store.configure({filename}) || store.read({{Kind::active, ""}}).value) return 4;
  if(store.commit({std::nullopt, "a", "low", "stamp"}).extent != Extent::committed) return 5;
  if(store.read({{Kind::active, ""}}).value != "a" || store.read({{Kind::effort, "a"}}).value != "low") return 6;
  auto stale = store.commit({std::string("wrong"), "b", "high", "stamp"});
  if(stale.code != Code::stale || stale.extent != Extent::not_applied || store.read({{Kind::effort, "b"}}).value) return 7;
  if(sqlite3_exec(db.get(),
                  "CREATE TRIGGER refuse_test BEFORE UPDATE ON pal_runtime_settings WHEN NEW.setting_key='active_llm_endpoint_id' "
                  "AND NEW.setting_value='b' BEGIN SELECT RAISE(ABORT,'test failure'); END",
                  nullptr, nullptr, nullptr) != SQLITE_OK)
    return 8;
  auto failed = store.commit({std::string("a"), "b", "high", "stamp"});
  if(failed.code != Code::storage || failed.extent != Extent::not_applied || store.read({{Kind::active, ""}}).value != "a" ||
     store.read({{Kind::effort, "b"}}).value)
    return 9;
  if(store
         .write({{Kind::active, ""},
                 " \xe3\x80\x80"
                 "a\xc2\xa0",
                 "stamp"})
         .extent != Extent::committed)
    return 10;
  if(store.commit({std::string("a"), "c", "high", "stamp"}).extent != Extent::committed || store.read({{Kind::active, ""}}).value != "c") return 11;
  auto batch = store.batch({{}, {{"reminder", "on"}, {"lead", "90"}}, "stamp"});
  if(batch.extent != Extent::committed || store.read({{Kind::literal, "lead"}}).value != "90") return 12;
  auto conflict = store.batch({{{"reminder", std::string("off")}}, {{"lead", "30"}}, "stamp"});
  if(conflict.code != Code::stale || store.read({{Kind::literal, "lead"}}).value != "90") return 13;
  if(sqlite3_exec(db.get(),
                  "CREATE TABLE llm_endpoints(endpoint_id TEXT PRIMARY KEY,provider TEXT,model_id TEXT,display_name TEXT,wire_shape TEXT,transport TEXT,"
                  "base_url TEXT,auth_kind TEXT,credential_ref TEXT,context_window INTEGER,max_output_tokens INTEGER,thinking_levels_blob TEXT,"
                  "default_thinking_level TEXT,supports_tools INTEGER,supports_streaming INTEGER,supports_vision INTEGER,input_modalities_blob TEXT,"
                  "output_modalities_blob TEXT,priority INTEGER,enabled INTEGER,capabilities_blob TEXT,notes TEXT);"
                  "INSERT INTO llm_endpoints VALUES('openai-a','openai','a',NULL,'openai_response','http','https://example.invalid','api_key_ref','fixture',"
                  "NULL,1000,'[\"off\"]','off',1,1,0,'[\"text\"]','[\"text\"]',2,1,'{}',NULL);"
                  "INSERT INTO llm_endpoints VALUES('openai-b','openai','b','name','openai_response','http','https://example.invalid','api_key_ref','fixture',"
                  "2000,NULL,'[\"off\"]','off',1,1,0,'[]','[]',1,0,'{}',NULL);",
                  nullptr, nullptr, nullptr) != SQLITE_OK)
    return 14;
  auto enabled = store.catalog({true});
  if(!enabled || enabled.rows.size() != 1 || enabled.rows[0].endpoint_id != "openai-a" || enabled.rows[0].context_window ||
     enabled.rows[0].max_output_tokens != 1000)
    return 15;
  auto all = store.catalog({false});
  if(!all || all.rows.size() != 2 || all.rows.front().endpoint_id != "openai-b" || all.rows.front().enabled) return 16;
  auto first = store.catalog_revision({true, {}});
  if(first.code != Code::ok || first.rows.size() != 1 || !first.rows[0].changed) return 30;
  auto key = first.rows[0].key;
  auto warm = store.catalog_revision({true, {key}});
  if(warm.code != Code::ok || warm.rows.size() != 1 || warm.rows[0].changed || warm.rows[0].key.token != key.token) return 31;
  if(sqlite3_exec(db.get(), "UPDATE llm_endpoints SET notes='new' WHERE endpoint_id='openai-a'", nullptr, nullptr, nullptr) != SQLITE_OK) return 32;
  auto changed = store.catalog_revision({true, {key}});
  if(changed.code != Code::ok || changed.rows.size() != 1 || !changed.rows[0].changed || changed.rows[0].key.token == key.token) return 33;
  if(sqlite3_exec(db.get(), "UPDATE llm_endpoints SET priority='bad' WHERE endpoint_id='openai-a'", nullptr, nullptr, nullptr) != SQLITE_OK) return 17;
  auto invalid = store.catalog({true});
  if(invalid.code != Code::invalid || !invalid.rows.empty()) return 18;
}
