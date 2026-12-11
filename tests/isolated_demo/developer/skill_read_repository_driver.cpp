#include "read_repository.hpp"
#include <cassert>
#include <cstdlib>
#include <unistd.h>

int main() {
  namespace sr = pal::native_v1::skill::read_repository;
  char name[] = "/tmp/pal-skill-read-fixture-XXXXXX";
  auto fd = mkstemp(name);
  assert(fd >= 0);
  assert(close(fd) == 0);
  sqlite3* raw = nullptr;
  assert(sqlite3_open_v2(name, &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
  constexpr char schema[] =
      "CREATE TABLE behavior_skills(skill_id TEXT PRIMARY KEY,module_id TEXT,title TEXT,summary TEXT,manual_text TEXT,source_kind TEXT,"
      "activation_terms_blob TEXT,capability_refs_blob TEXT,metadata_blob TEXT,enabled INTEGER,created_at TEXT,updated_at TEXT);"
      "INSERT INTO behavior_skills VALUES('beta','skill','Beta','second','manual two','declared','[\"b\"]','[]','{\"status\":\"active\",\"version\":2}',1,'1','2');"
      "INSERT INTO behavior_skills VALUES('alpha','plugin','Alpha','first','manual one','learned','[\"a\",\"c\"]','[\"tool\"]','{}',0,'3','4');";
  assert(sqlite3_exec(raw, schema, nullptr, nullptr, nullptr) == SQLITE_OK);
  assert(sqlite3_close(raw) == SQLITE_OK);
  const sr::Owner owner(1, name);
  assert(owner.status().code == sr::Code::ok);
  auto all = owner.query(static_cast<unsigned>(sr::Query::skills), "");
  assert(all.code == sr::Code::ok && all.rows.size() == 2);
  // Ordered by skill_id; text and integer columns keep their declared types.
  assert(std::get<std::string>(all.rows[0][0]) == "alpha" && std::get<std::string>(all.rows[1][0]) == "beta");
  assert(std::get<std::int64_t>(all.rows[0][9]) == 0 && std::get<std::int64_t>(all.rows[1][9]) == 1);
  assert(std::get<std::string>(all.rows[1][8]) == "{\"status\":\"active\",\"version\":2}");
  assert(std::get<std::string>(all.rows[0][6]) == "[\"a\",\"c\"]");
  auto one = owner.query(static_cast<unsigned>(sr::Query::skill), "beta");
  assert(one.code == sr::Code::ok && one.rows.size() == 1 && one.rows[0] == all.rows[1]);
  // A missing skill is an empty read, not a failure; an unknown operation is refused.
  assert(owner.query(static_cast<unsigned>(sr::Query::skill), "missing").rows.empty());
  assert(owner.query(2, "").code == sr::Code::invalid);
  assert(owner.query(static_cast<unsigned>(sr::Query::skill), "x' OR 1=1 --").rows.empty());
  // The owner opens read-only: the schema it requires can be taken away by the writer.
  assert(sqlite3_open_v2(name, &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
  assert(sqlite3_exec(raw, "DROP TABLE behavior_skills", nullptr, nullptr, nullptr) == SQLITE_OK);
  assert(sqlite3_close(raw) == SQLITE_OK);
  const sr::Owner missing_table(1, name);
  assert(missing_table.status().code == sr::Code::schema);
  assert(missing_table.query(static_cast<unsigned>(sr::Query::skills), "").code == sr::Code::schema);
  const sr::Owner wrong_version(2, name);
  assert(wrong_version.status().code == sr::Code::invalid);
  const sr::Owner absent(1, "/nonexistent/pal-skill-read-fixture/pal.sqlite3");
  assert(absent.status().code == sr::Code::storage);
  assert(unlink(name) == 0);
  assert(owner.query(static_cast<unsigned>(sr::Query::skills), "").code == sr::Code::storage);
}
