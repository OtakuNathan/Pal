#pragma once
#include "endpoint_configuration.hpp"
#include "local_endpoint.hpp"
#include <set>

namespace pal::native_v1::channel {
// Only exact active declarations can mount. This cold read is performed
// under the retained runtime-root lease before opening the dialog graph.
// The generic roster carries no unrelated provider-private bindings.
[[nodiscard]] inline LocalSelection configured_local_endpoint(std::string root) {
  using C = LocalSelectionCode;
  sqlite3* raw = nullptr;
  auto code = sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
  sqlite::Database db(raw);
  if(code != SQLITE_OK) return LocalSelectionFailure{C::storage, code};
  if((code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr)) != SQLITE_OK) return LocalSelectionFailure{C::storage, code};
  auto inventory = configuration::read(raw);
  if(auto* failure = std::get_if<configuration::Fault>(&inventory)) return LocalSelectionFailure{C::storage, failure->sqlite_code};
  auto rows = std::get<configuration::Inventory>(std::move(inventory));
  LocalSocketPlan selected;
  std::set<std::string> bindings;
  for(auto& row : rows) {
    if(!row.enabled || row.detached) continue;
    if(row.kind != "socket") return LocalSelectionFailure{C::unsupported};
    if(selected.size() == max_local_endpoints) return LocalSelectionFailure{C::ambiguous};
    sqlite3_stmt* statement = nullptr;
    code = sqlite3_prepare_v2(raw, "SELECT binding_key FROM channel_endpoints WHERE endpoint_id=?1", -1, &statement, nullptr);
    sqlite::Statement query(statement);
    if(code != SQLITE_OK || (code = sqlite::bind_text(statement, 1, row.id)) != SQLITE_OK || (code = sqlite3_step(statement)) != SQLITE_ROW)
      return LocalSelectionFailure{C::storage, code};
    auto binding = sqlite::column_text(statement, 0);
    if(!binding.valid || !binding.value || !local_binding(root, *binding.value)) return LocalSelectionFailure{C::binding};
    if(!bindings.insert(*binding.value).second) return LocalSelectionFailure{C::ambiguous};
    if((code = sqlite3_step(statement)) != SQLITE_DONE) return LocalSelectionFailure{C::storage, code};
    if((code = sqlite3_finalize(query.release())) != SQLITE_OK) return LocalSelectionFailure{C::storage, code};
    selected.push_back({root, std::move(row.id), std::move(*binding.value), 0});
  }
  if(selected.empty()) return LocalSelectionFailure{C::missing};
  if((code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr)) != SQLITE_OK) return LocalSelectionFailure{C::storage, code};
  auto* closing = db.release();
  if((code = sqlite3_close(closing)) != SQLITE_OK) {
    sqlite3_close_v2(closing);
    return LocalSelectionFailure{C::storage, code};
  }
  return selected;
}
}
