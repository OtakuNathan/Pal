#pragma once
#include "pal_native/model_settings_values.hpp"
#include <sqlite3.h>
#include <limits>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>

namespace pal::native_v1::model::settings {
namespace detail {
inline std::size_t space_width(std::string_view text) noexcept {
  if(text.empty()) return 0;
  auto first = static_cast<unsigned char>(text.front());
  if((first >= 0x09 && first <= 0x0d) || (first >= 0x1c && first <= 0x20)) return 1;
  if(text.starts_with("\xc2\x85") || text.starts_with("\xc2\xa0")) return 2;
  if(text.size() < 3) return 0;
  auto second = static_cast<unsigned char>(text[1]), third = static_cast<unsigned char>(text[2]);
  return (first == 0xe1 && second == 0x9a && third == 0x80) ||
                 (first == 0xe2 && second == 0x80 && ((third >= 0x80 && third <= 0x8a) || third == 0xa8 || third == 0xa9 || third == 0xaf)) ||
                 (first == 0xe2 && second == 0x81 && third == 0x9f) || (first == 0xe3 && second == 0x80 && third == 0x80)
             ? 3
             : 0;
}
inline std::string strip(std::string value) {
  std::string_view remaining = value;
  while(auto width = space_width(remaining)) remaining.remove_prefix(width);
  auto first = value.size() - remaining.size();
  std::size_t last = first;
  for(std::size_t pos = first; pos < value.size();) {
    if(auto width = space_width(std::string_view(value).substr(pos))) {
      pos += width;
    } else {
      // Scan a non-whitespace UTF-8 byte without interpreting its contents.
      last = ++pos;
    }
  }
  return value.substr(first, last - first);
}
inline std::optional<std::string> normalized_active(std::optional<std::string> value) {
  if(!value) return {};
  auto normalized = strip(std::move(*value));
  return normalized.empty() ? std::nullopt : std::optional<std::string>(std::move(normalized));
}
inline std::optional<std::string> setting_key(Key key) {
  if(key.kind == Kind::literal) return std::move(key.endpoint);
  if(key.kind == Kind::active) return key.endpoint.empty() ? std::optional<std::string>("active_llm_endpoint_id") : std::nullopt;
  if(key.kind != Kind::effort || key.endpoint.empty() || strip(key.endpoint) != key.endpoint) return {};
  return "think_level:" + key.endpoint;
}
inline Reply sqlite_failure(int error, Extent extent = Extent::not_applied, int cleanup = 0) noexcept {
  auto primary = error & 0xff;
  return {primary == SQLITE_BUSY || primary == SQLITE_LOCKED ? Code::busy : Code::storage, error, cleanup, extent};
}
struct DatabaseClose {
  void operator()(sqlite3* value) const noexcept {
    if(value) (void)sqlite3_close_v2(value);
  }
};
struct StatementClose {
  void operator()(sqlite3_stmt* value) const noexcept {
    if(value) (void)sqlite3_finalize(value);
  }
};
using Database = std::unique_ptr<sqlite3, DatabaseClose>;
using Statement = std::unique_ptr<sqlite3_stmt, StatementClose>;
inline int bind_text(sqlite3_stmt* statement, int at, std::string_view text) noexcept {
  if(text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) return SQLITE_TOOBIG;
  return sqlite3_bind_text(statement, at, text.data(), static_cast<int>(text.size()), SQLITE_TRANSIENT);
}
inline constexpr char select_sql[] = "SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?1";
inline constexpr char upsert_sql[] = "INSERT INTO pal_runtime_settings(setting_key,setting_value,updated_at) VALUES(?1,?2,?3) "
                                     "ON CONFLICT(setting_key) DO UPDATE SET setting_value=excluded.setting_value,updated_at=excluded.updated_at";
}

class Store {
  // Single model FF owner lane. SQLite handles are not shared with the
  // Python provisioning connection or another owner thread.
  detail::Database database_;
  Reply read_key(std::string key) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(database_.get(), detail::select_sql, -1, &raw, nullptr);
    detail::Statement statement(raw);
    if(code != SQLITE_OK) return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
    if((code = detail::bind_text(statement.get(), 1, key)) != SQLITE_OK) return detail::sqlite_failure(code);
    code = sqlite3_step(statement.get());
    if(code == SQLITE_DONE) return {};
    if(code != SQLITE_ROW) return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
    if(sqlite3_column_type(statement.get(), 0) != SQLITE_TEXT) return {Code::invalid};
    auto* text = sqlite3_column_text(statement.get(), 0);
    if(!text) return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
    auto count = sqlite3_column_bytes(statement.get(), 0);
    return {Code::ok, 0, 0, Extent::not_applied, std::string(reinterpret_cast<char const*>(text), static_cast<std::size_t>(count))};
  }
  Reply write_key(std::string key, std::string value, std::string stamp) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(database_.get(), detail::upsert_sql, -1, &raw, nullptr);
    detail::Statement statement(raw);
    if(code != SQLITE_OK) return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
    if((code = detail::bind_text(statement.get(), 1, key)) != SQLITE_OK || (code = detail::bind_text(statement.get(), 2, value)) != SQLITE_OK ||
       (code = detail::bind_text(statement.get(), 3, stamp)) != SQLITE_OK)
      return detail::sqlite_failure(code);
    code = sqlite3_step(statement.get());
    if(code != SQLITE_DONE) return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
    return {};
  }
  Reply rollback(Reply cause, bool commit_attempted = false) noexcept {
    if(sqlite3_get_autocommit(database_.get())) {
      if(commit_attempted) cause.extent = Extent::unknown;
      return cause;
    }
    auto code = sqlite3_exec(database_.get(), "ROLLBACK", nullptr, nullptr, nullptr);
    if(code == SQLITE_OK) return cause;
    cause.cleanup_code = sqlite3_extended_errcode(database_.get());
    cause.extent = Extent::unknown;
    database_.reset(); // do not use a connection whose transaction could not be settled
    return cause;
  }
  Reply finish_transaction() noexcept {
    auto code = sqlite3_exec(database_.get(), "COMMIT", nullptr, nullptr, nullptr);
    if(code != SQLITE_OK) return rollback(detail::sqlite_failure(sqlite3_extended_errcode(database_.get())), true);
    return {Code::ok, 0, 0, Extent::committed};
  }

public:
  [[nodiscard]] Reply configure(Configure value) {
    if(value.path.empty() || value.path.find('\0') != std::string::npos || database_) return {Code::invalid};
    sqlite3* raw = nullptr;
    auto code = sqlite3_open_v2(value.path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, nullptr);
    detail::Database candidate(raw);
    if(code != SQLITE_OK) return detail::sqlite_failure(code);
    if((code = sqlite3_busy_timeout(candidate.get(), 5000)) != SQLITE_OK) return detail::sqlite_failure(code);
    sqlite3_stmt* test = nullptr;
    code = sqlite3_prepare_v2(candidate.get(), detail::upsert_sql, -1, &test, nullptr);
    detail::Statement statement(test);
    if(code != SQLITE_OK) return detail::sqlite_failure(sqlite3_extended_errcode(candidate.get()));
    database_ = std::move(candidate);
    return {};
  }
  [[nodiscard]] Reply read(Read value) {
    if(!database_) return {Code::unavailable};
    auto key = detail::setting_key(std::move(value.key));
    if(!key) return {Code::invalid};
    return read_key(std::move(*key));
  }
  [[nodiscard]] Reply write(Write value) {
    if(!database_) return {Code::unavailable};
    if(value.timestamp.empty() || (value.key.kind == Kind::effort && value.value.empty())) return {Code::invalid};
    auto key = detail::setting_key(std::move(value.key));
    if(!key) return {Code::invalid};
    auto reply = write_key(std::move(*key), std::move(value.value), std::move(value.timestamp));
    if(reply) reply.extent = Extent::committed;
    else if((reply.sqlite_code & 0xff) == SQLITE_IOERR) reply.extent = Extent::unknown;
    return reply;
  }
  [[nodiscard]] Reply commit(Commit value) {
    if(!database_) return {Code::unavailable};
    if(value.target.empty() || detail::strip(value.target) != value.target || value.effort.empty() || value.timestamp.empty()) return {Code::invalid};
    auto code = sqlite3_exec(database_.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    if(code != SQLITE_OK) return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
    auto current = read_key("active_llm_endpoint_id");
    if(!current) return rollback(std::move(current));
    if(detail::normalized_active(std::move(current.value)) != detail::normalized_active(std::move(value.expected_active))) return rollback({Code::stale});
    auto result = write_key("think_level:" + value.target, std::move(value.effort), value.timestamp);
    if(!result) return rollback(std::move(result));
    result = write_key("active_llm_endpoint_id", std::move(value.target), std::move(value.timestamp));
    if(!result) return rollback(std::move(result));
    return finish_transaction();
  }
  [[nodiscard]] Reply batch(Batch value) {
    if(!database_) return {Code::unavailable};
    if(value.timestamp.empty() || value.writes.empty()) return {Code::invalid};
    auto code = sqlite3_exec(database_.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    if(code != SQLITE_OK) return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
    for(auto& expected : value.expected) {
      auto current = read_key(std::move(expected.key));
      if(!current) return rollback(std::move(current));
      if(current.value != expected.value) return rollback({Code::stale});
    }
    for(auto& entry : value.writes) {
      auto result = write_key(std::move(entry.key), std::move(entry.value), value.timestamp);
      if(!result) return rollback(std::move(result));
    }
    return finish_transaction();
  }
  [[nodiscard]] Reply apply(Command value) {
    return std::visit(
        [this](auto command) -> Reply {
          using T = decltype(command);
          if constexpr(std::is_same_v<T, Configure>) return configure(std::move(command));
          else if constexpr(std::is_same_v<T, Read>) return read(std::move(command));
          else if constexpr(std::is_same_v<T, Write>) return write(std::move(command));
          else if constexpr(std::is_same_v<T, Commit>) return commit(std::move(command));
          else return batch(std::move(command));
        },
        std::move(value));
  }
};
}
