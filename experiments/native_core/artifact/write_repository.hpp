#pragma once
#include "read_repository.hpp"
#include "pal_native/json_tokens.hpp"
#include <type_traits>

namespace pal::native_v1::artifact::read_repository {
inline constexpr unsigned write_contract_version = 1;
enum class WriteQuery : unsigned { record, representation, hot, migrate_cleanup, delete_representations, delete_hot };
enum class Extent : unsigned { not_applied, committed, rolled_back, unknown };
struct Mutation {
  Row fields;
};
struct WriteReceipt {
  Code code = Code::ok;
  int system = SQLITE_OK, cleanup = SQLITE_OK;
  Extent extent = Extent::not_applied;
  std::int64_t count{};
  std::vector<Row> rows{};
};
inline bool object_field(std::string_view value) {
  auto parsed = ir::split_json_object_strict(value);
  return std::holds_alternative<ir::JsonObjectMembers>(parsed);
}
class WriteOwner final {
  std::string path_;
  WriteReceipt ready_{Code::invalid};
  using Connection = std::variant<sqlite::Database, WriteReceipt>;
  Connection open() const {
    sqlite3* raw = nullptr;
    auto code = sqlite3_open_v2(path_.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    sqlite::Database db(raw);
    if(code != SQLITE_OK) return WriteReceipt{Code::storage, code};
    if((code = sqlite3_busy_timeout(raw, 5000)) != SQLITE_OK) return WriteReceipt{Code::storage, code};
    if((code = sqlite3_exec(raw, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr)) != SQLITE_OK) return WriteReceipt{Code::storage, code};
    return db;
  }
  static WriteReceipt rollback(sqlite3* db, WriteReceipt result, bool committing = false) {
    if(sqlite3_get_autocommit(db)) {
      result.extent = committing ? Extent::unknown : Extent::rolled_back;
      return result;
    }
    result.cleanup = sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    result.extent = result.cleanup == SQLITE_OK ? Extent::rolled_back : Extent::unknown;
    return result;
  }
  static WriteReceipt execute(sqlite3* db, std::string sql, Row fields) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if(code != SQLITE_OK) return {Code::storage, code};
    if(static_cast<std::size_t>(sqlite3_bind_parameter_count(raw)) != fields.size()) return {Code::invalid};
    for(std::size_t i = 0; i < fields.size(); ++i) {
      code = std::visit(
          [&](auto value) {
            if constexpr(std::is_same_v<decltype(value), std::string>) return sqlite::bind_text(raw, static_cast<int>(i + 1), value);
            else return sqlite3_bind_int64(raw, static_cast<int>(i + 1), value);
          },
          std::move(fields[i]));
      if(code != SQLITE_OK) return {Code::storage, code};
    }
    if((code = sqlite3_step(raw)) != SQLITE_DONE) return {Code::storage, code};
    auto count = sqlite3_changes64(db);
    if((code = sqlite3_finalize(stmt.release())) != SQLITE_OK) return {Code::storage, code};
    return {Code::ok, SQLITE_OK, SQLITE_OK, Extent::not_applied, count};
  }
  static Query lookup_query(WriteQuery op) noexcept {
    return op == WriteQuery::record ? Query::record : op == WriteQuery::representation ? Query::representation : Query::hot;
  }
  static WriteReceipt from_read(Receipt value) { return {value.code, value.system, SQLITE_OK, Extent::not_applied, 0, std::move(value.rows)}; }
  static bool valid(WriteQuery op, Mutation const& data, std::string_view timestamp) {
    auto const& fields = data.fields;
    if(op == WriteQuery::migrate_cleanup) return fields.empty();
    if(op == WriteQuery::delete_representations || op == WriteQuery::delete_hot) return fields.size() == 1 && std::holds_alternative<std::string>(fields[0]);
    auto selected = selection(lookup_query(op), "", "");
    if(fields.size() != selected.integers.size()) return false;
    for(std::size_t i = 0; i < fields.size(); ++i)
      if(selected.integers[i] != std::holds_alternative<std::int64_t>(fields[i])) return false;
    if(op == WriteQuery::record && !object_field(std::get<std::string>(fields[15]))) return false;
    if(op == WriteQuery::representation && (!object_field(std::get<std::string>(fields[3])) || !object_field(std::get<std::string>(fields[10])))) return false;
    return op == WriteQuery::hot || !timestamp.empty();
  }
  static WriteReceipt upsert(sqlite3* db, WriteQuery op, Mutation value, std::string timestamp) {
    auto id = std::get<std::string>(value.fields[0]);
    auto kind = lookup_query(op);
    if(op != WriteQuery::hot) {
      const std::size_t created = op == WriteQuery::record ? 16 : 11;
      const std::size_t updated = created + 1;
      if(std::get<std::string>(value.fields[created]).empty()) {
        auto existing = Owner::read(db, selection(kind, id, ""));
        if(existing.code != Code::ok) return from_read(std::move(existing));
        if(existing.rows.size() > 1) return {Code::schema, SQLITE_CONSTRAINT};
        value.fields[created] = existing.rows.empty() ? Field(timestamp) : std::move(existing.rows.front()[created]);
      }
      if(std::get<std::string>(value.fields[updated]).empty()) value.fields[updated] = std::move(timestamp);
    }
    std::string sql = "INSERT OR REPLACE INTO ";
    if(op == WriteQuery::record) sql += std::string("artifact_records(") + record_columns + ")";
    else if(op == WriteQuery::representation) sql += std::string("artifact_representations(") + representation_columns + ")";
    else sql += std::string("artifact_hot_states(") + hot_columns + ")";
    sql += " VALUES(";
    for(std::size_t i = 0; i < value.fields.size(); ++i) sql += (i ? ",?" : "?");
    sql += ")";
    auto result = execute(db, std::move(sql), std::move(value.fields));
    if(result.code != Code::ok) return result;
    auto observed = Owner::read(db, selection(kind, std::move(id), ""));
    if(observed.code != Code::ok) return from_read(std::move(observed));
    if(observed.rows.size() != 1) return {Code::schema, SQLITE_CONSTRAINT};
    result.rows = std::move(observed.rows);
    return result;
  }

public:
  explicit WriteOwner(unsigned version, std::string path) : path_(std::move(path)) {
    if(version != write_contract_version || path_.empty() || path_.find('\0') != path_.npos) return;
    auto read_status = Owner(contract_version, path_).status();
    if(read_status.code != Code::ok) {
      ready_ = from_read(std::move(read_status));
      return;
    }
    auto opened = open();
    if(auto* failure = std::get_if<WriteReceipt>(&opened)) {
      ready_ = std::move(*failure);
      return;
    }
    auto& db = std::get<sqlite::Database>(opened);
    if(sqlite3_db_readonly(db.get(), "main") != 0) {
      ready_ = {Code::storage, SQLITE_READONLY};
      return;
    }
    ready_ = {};
  }
  WriteReceipt status() const { return ready_; }
  WriteReceipt mutate(unsigned operation, Mutation value, std::string timestamp) const {
    if(ready_.code != Code::ok) return ready_;
    if(operation > static_cast<unsigned>(WriteQuery::delete_hot)) return {Code::invalid};
    auto op = static_cast<WriteQuery>(operation);
    if(!valid(op, value, timestamp)) return {Code::invalid};
    auto opened = open();
    if(auto* failure = std::get_if<WriteReceipt>(&opened)) return std::move(*failure);
    auto& db = std::get<sqlite::Database>(opened);
    auto code = sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    if(code != SQLITE_OK) return {Code::storage, code};
    WriteReceipt result;
    if(op <= WriteQuery::hot) result = upsert(db.get(), op, std::move(value), std::move(timestamp));
    else if(op == WriteQuery::migrate_cleanup)
      result = execute(
          db.get(),
          "UPDATE artifact_records SET status='retiring' WHERE status='retired' AND COALESCE(json_extract(metadata_blob,'$.managed_cleanup'),'')!='complete'",
          {});
    else
      result = execute(db.get(),
                       op == WriteQuery::delete_representations ? "DELETE FROM artifact_representations WHERE artifact_id=?"
                                                                : "DELETE FROM artifact_hot_states WHERE artifact_id=?",
                       std::move(value.fields));
    if(result.code != Code::ok) return rollback(db.get(), std::move(result));
    if((code = sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr)) != SQLITE_OK) return rollback(db.get(), {Code::storage, code}, true);
    result.extent = Extent::committed;
    return result;
  }
};
}
