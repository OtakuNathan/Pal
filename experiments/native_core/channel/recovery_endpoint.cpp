#include "recovery_endpoint.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include "pal_native/archive_calendar.hpp"
#include "pal_native/utf8_validate.hpp"
#include <algorithm>
#include <filesystem>

namespace pal::native_v1::channel {
namespace {
using Stage = RecoveryConfigStage;
using Extent = RecoveryConfigExtent;
using Result = RecoveryConfigResult;
bool valid_id(std::string const& id) noexcept {
  return !id.empty() && utf8::valid_utf8(id) && id.find_first_not_of(" \t\r\n") != id.npos &&
         std::ranges::none_of(id, [](unsigned char c) { return c < 32 || c == 127; });
}
class Store {
  sqlite::Database db_;

public:
  explicit Store(sqlite::Database db) : db_(std::move(db)) {}
  RecoveryConfigFailure failure(Stage stage, int code = 0) const noexcept {
    RecoveryConfigFailure result{stage, code};
    if(!sqlite3_get_autocommit(db_.get())) {
      if(sqlite3_exec(db_.get(), "ROLLBACK", nullptr, nullptr, nullptr) != SQLITE_OK) {
        result.cleanup_code = sqlite3_extended_errcode(db_.get());
        result.extent = Extent::unknown;
      }
    } else if(stage == Stage::commit) result.extent = Extent::unknown;
    return result;
  }
  Result ensure(RecoveryEndpoint value, std::string timestamp) {
    if(auto code = sqlite3_exec(db_.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr); code != SQLITE_OK)
      return failure(Stage::begin, sqlite3_extended_errcode(db_.get()));
    // First choice is the existing ID carrying the exact recovery binding.
    // Otherwise the reserved wizard ID may migrate its old socket path.
    {
      sqlite3_stmt* raw = nullptr;
      auto code = sqlite3_prepare_v2(db_.get(), "SELECT endpoint_id FROM channel_endpoints WHERE channel_kind='socket' AND binding_key=?1", -1, &raw, nullptr);
      sqlite::Statement select(raw);
      if(code != SQLITE_OK || (code = sqlite::bind_text(select.get(), 1, value.binding)) != SQLITE_OK) return failure(Stage::inspect, code);
      code = sqlite3_step(select.get());
      if(code == SQLITE_ROW) {
        auto found = sqlite::column_text(select.get(), 0);
        if(!found.valid || !found.value || !valid_id(*found.value)) return failure(Stage::identity);
        value.endpoint = std::move(*found.value);
        if((code = sqlite3_step(select.get())) != SQLITE_DONE) return failure(Stage::identity, code);
      } else if(code != SQLITE_DONE) return failure(Stage::inspect, code);
    }
    if(value.endpoint.empty()) {
      value.endpoint = "socket_default";
      sqlite3_stmt* raw = nullptr;
      auto code = sqlite3_prepare_v2(db_.get(), "SELECT channel_kind FROM channel_endpoints WHERE endpoint_id='socket_default'", -1, &raw, nullptr);
      sqlite::Statement existing(raw);
      if(code != SQLITE_OK) return failure(Stage::inspect, code);
      code = sqlite3_step(existing.get());
      if(code == SQLITE_ROW) {
        auto kind = sqlite::column_text(existing.get(), 0);
        if(!kind.valid || kind.value != "socket") return failure(Stage::identity);
        if((code = sqlite3_step(existing.get())) != SQLITE_DONE) return failure(Stage::identity, code);
      } else if(code != SQLITE_DONE) return failure(Stage::inspect, code);
    }
    {
      // Match default_channel_endpoints + upsert from the portable wizard.
      // Update only that declared subset; preserve existing ancillary
      // presentation settings, creation time, and every unrelated row.
      constexpr char sql[] =
          "INSERT INTO channel_endpoints(endpoint_id,channel_kind,binding_key,enabled,max_message_chars,preferred_parse_mode,"
          "segment_by_default,preserve_code_blocks,supports_typing,supports_receipt_marker,supports_message_edit,"
          "binding_metadata,send_policy_blob,created_at,updated_at,detached_at)"
          " VALUES(?1,'socket',?2,1,NULL,NULL,0,1,0,0,0,'{}','{}',?3,?3,NULL)"
          " ON CONFLICT(endpoint_id) DO UPDATE SET channel_kind='socket',binding_key=excluded.binding_key,enabled=1,"
          "detached_at=NULL,supports_typing=0,supports_receipt_marker=0,binding_metadata='{}',send_policy_blob='{}',updated_at=excluded.updated_at";
      sqlite3_stmt* raw = nullptr;
      auto code = sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr);
      sqlite::Statement write(raw);
      if(code != SQLITE_OK || (code = sqlite::bind_text(write.get(), 1, value.endpoint)) != SQLITE_OK ||
         (code = sqlite::bind_text(write.get(), 2, value.binding)) != SQLITE_OK || (code = sqlite::bind_text(write.get(), 3, timestamp)) != SQLITE_OK)
        return failure(Stage::write, code);
      if((code = sqlite3_step(write.get())) != SQLITE_DONE || sqlite3_changes(db_.get()) != 1) return failure(Stage::write, code);
    }
    {
      // The independent common text composition has one mounted recovery
      // socket. Count active, attached extra declarations without reading
      // their provider-private settings or claiming those hubs are mounted.
      sqlite3_stmt* raw = nullptr;
      auto code = sqlite3_prepare_v2(db_.get(), "SELECT count(*) FROM channel_endpoints WHERE enabled=1 AND detached_at IS NULL AND endpoint_id<>?1", -1, &raw,
                                     nullptr);
      sqlite::Statement inventory(raw);
      if(code != SQLITE_OK || (code = sqlite::bind_text(inventory.get(), 1, value.endpoint)) != SQLITE_OK ||
         (code = sqlite3_step(inventory.get())) != SQLITE_ROW || sqlite3_column_type(inventory.get(), 0) != SQLITE_INTEGER)
        return failure(Stage::inventory, code);
      auto count = sqlite3_column_int64(inventory.get(), 0);
      if(count < 0 || (code = sqlite3_step(inventory.get())) != SQLITE_DONE) return failure(Stage::inventory, code);
      value.unmounted = static_cast<std::uint64_t>(count);
    }
    if(auto code = sqlite3_exec(db_.get(), "COMMIT", nullptr, nullptr, nullptr); code != SQLITE_OK)
      return failure(Stage::commit, sqlite3_extended_errcode(db_.get()));
    return value;
  }
};
}
RecoveryConfigResult ensure_recovery_endpoint(std::string root) {
  std::error_code ec;
  auto canonical = std::filesystem::canonical(root, ec).string();
  if(ec || root.empty() || root != canonical) return RecoveryConfigFailure{Stage::root};
  auto clock = persistence::archive_calendar::now();
  if(!clock) return RecoveryConfigFailure{Stage::clock};
  sqlite3* raw = nullptr;
  auto code = sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, nullptr);
  sqlite::Database db(raw);
  if(code != SQLITE_OK) return RecoveryConfigFailure{Stage::open, code};
  if((code = sqlite3_busy_timeout(db.get(), 0)) != SQLITE_OK) return RecoveryConfigFailure{Stage::open, code};
  auto binding = root + "/pal.sock";
  Store store(std::move(db));
  return store.ensure({std::move(root), {}, std::move(binding)}, std::move(clock->recorded_at));
}
}
