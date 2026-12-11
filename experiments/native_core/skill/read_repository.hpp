#pragma once
#include "../artifact/read_repository.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <cstdint>
#include <variant>
#include <vector>

namespace pal::native_v1::skill::read_repository {
// Read-only custody of the legacy `behavior_skills` table for a process that
// owns no Python database: the native resident's tool facet and a native role.
// Only typed receipt values leave this owner; nothing is opened for writing.
// The receipt, code and row vocabulary is the artifact reader's: one
// read-receipt shape for the plugin tables a native process reads.
inline constexpr unsigned contract_version = 1;
using artifact::read_repository::Code;
using artifact::read_repository::Field;
using artifact::read_repository::Receipt;
using artifact::read_repository::Row;
enum class Query : unsigned { skill, skills };
inline Receipt refusal(Code code, int system = SQLITE_OK) {
  Receipt value;
  value.code = code;
  value.system = system;
  return value;
}
// The legacy column order. The three blobs are the JSON text peewee stored.
inline constexpr char skill_columns[] =
    "skill_id,module_id,title,summary,manual_text,source_kind,activation_terms_blob,capability_refs_blob,metadata_blob,enabled,created_at,updated_at";
struct Select {
  std::string sql;
  std::vector<std::string> parameters;
  std::vector<bool> integers;
};
inline Select selection(Query query, std::string skill_id) {
  Select value;
  value.sql = std::string("SELECT ") + skill_columns + " FROM behavior_skills";
  value.integers.assign(12, false);
  value.integers[9] = true;
  if(query == Query::skill) {
    value.sql += " WHERE skill_id=?";
    value.parameters.emplace_back(std::move(skill_id));
  } else value.sql += " ORDER BY skill_id";
  return value;
}
class Owner final {
  std::string path_;
  Receipt ready_;
  using Connection = std::variant<sqlite::Database, Receipt>;
  Connection open() const {
    sqlite3* raw = nullptr;
    auto code = sqlite3_open_v2(path_.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
    sqlite::Database db(raw);
    if(code != SQLITE_OK) return refusal(Code::storage, code);
    if((code = sqlite3_busy_timeout(raw, 5000)) != SQLITE_OK) return refusal(Code::storage, code);
    if((code = sqlite3_exec(raw, "PRAGMA query_only=ON", nullptr, nullptr, nullptr)) != SQLITE_OK) return refusal(Code::storage, code);
    return db;
  }
  static Receipt read(sqlite3* db, Select value, bool inventory = false) {
    sqlite3_stmt* raw = nullptr;
    if(inventory) value.sql += " LIMIT 0";
    auto code = sqlite3_prepare_v2(db, value.sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if(code != SQLITE_OK) return refusal(Code::schema, code);
    for(std::size_t i = 0; i < value.parameters.size(); ++i)
      if((code = sqlite::bind_text(raw, static_cast<int>(i + 1), value.parameters[i])) != SQLITE_OK) return refusal(Code::storage, code);
    if(static_cast<std::size_t>(sqlite3_column_count(raw)) != value.integers.size()) return refusal(Code::schema, SQLITE_MISMATCH);
    Receipt result;
    while((code = sqlite3_step(raw)) == SQLITE_ROW) {
      Row row;
      row.reserve(value.integers.size());
      for(std::size_t i = 0; i < value.integers.size(); ++i) {
        auto column = static_cast<int>(i);
        if(value.integers[i]) {
          if(sqlite3_column_type(raw, column) != SQLITE_INTEGER) return refusal(Code::schema, SQLITE_MISMATCH);
          row.emplace_back(static_cast<std::int64_t>(sqlite3_column_int64(raw, column)));
        } else {
          auto text = sqlite::column_text(raw, column);
          if(!text.valid || !text.value) return refusal(Code::schema, SQLITE_MISMATCH);
          row.emplace_back(std::move(*text.value));
        }
      }
      result.rows.emplace_back(std::move(row));
    }
    if(code != SQLITE_DONE) return refusal(Code::storage, code);
    if((code = sqlite3_finalize(statement.release())) != SQLITE_OK) return refusal(Code::storage, code);
    return result;
  }

public:
  explicit Owner(unsigned version, std::string path) : path_(std::move(path)) {
    ready_.code = Code::invalid;
    if(version != contract_version || path_.empty() || path_.find('\0') != path_.npos) return;
    auto opened = open();
    if(auto* failure = std::get_if<Receipt>(&opened)) {
      ready_ = std::move(*failure);
      return;
    }
    ready_ = read(std::get<sqlite::Database>(opened).get(), selection(Query::skills, ""), true);
  }
  Receipt status() const { return ready_; }
  Receipt query(unsigned operation, std::string skill_id) const {
    if(ready_.code != Code::ok) return ready_;
    if(operation != static_cast<unsigned>(Query::skill) && operation != static_cast<unsigned>(Query::skills)) return refusal(Code::invalid);
    auto opened = open();
    if(auto* failure = std::get_if<Receipt>(&opened)) return std::move(*failure);
    return read(std::get<sqlite::Database>(opened).get(), selection(static_cast<Query>(operation), std::move(skill_id)));
  }
};
}
