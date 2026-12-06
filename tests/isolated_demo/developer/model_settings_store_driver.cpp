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
}
