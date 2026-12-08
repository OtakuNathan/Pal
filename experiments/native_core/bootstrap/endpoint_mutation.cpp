#include "runtime_root_lease.hpp"
#include "../model/endpoint_mutation.hpp"
#include "../model/endpoint_insert.hpp"
#include "../persistence/legacy_display.hpp"
#include <cstdio>
#include <filesystem>

namespace pal::native_v1::bootstrap {
namespace {
namespace e = model::endpoints;
namespace s = model::settings;
using Json = nlohmann::ordered_json;
int error(std::string_view stage, int code, int system, s::Extent extent, RuntimeLeaseCleanup cleanup = {}, int directory_cleanup = 0) {
  auto output = Json{{"status", "error"},
                     {"stage", stage},
                     {"code", code},
                     {"system", system},
                     {"extent", static_cast<int>(extent)},
                     {"package_cleanup", cleanup.package},
                     {"root_cleanup", cleanup.root},
                     {"directory_cleanup", directory_cleanup}}
                    .dump();
  std::fprintf(stderr, "pal-native llm: %s\n", output.c_str());
  return 2;
}
int erase_error(e::EraseFault fault, RuntimeLeaseCleanup cleanup) {
  static constexpr std::string_view stages[] = {"input",   "open",     "begin",  "schema",       "catalogue", "active",
                                                "missing", "endpoint", "effort", "clear_active", "commit"};
  auto output = Json{{"status", "error"},
                     {"stage", stages[static_cast<unsigned>(fault.stage)]},
                     {"storage_code", static_cast<int>(fault.storage.code)},
                     {"sqlite_code", fault.storage.sqlite_code},
                     {"cleanup_code", fault.storage.cleanup_code},
                     {"extent", static_cast<int>(fault.storage.extent)},
                     {"package_cleanup", cleanup.package},
                     {"root_cleanup", cleanup.root}}
                    .dump();
  std::fprintf(stderr, "pal-native llm: %s\n", output.c_str());
  return 2;
}
}
int erase_endpoint(std::string root, std::string endpoint) {
  endpoint = text::strip(std::move(endpoint));
  if(endpoint.empty() || !ir::valid_utf8(endpoint) || endpoint.find('\0') != endpoint.npos) return error("input", 1, 0, s::Extent::not_applied);
  // The legacy human acknowledgement uses Python repr for the identity.
  // Prepare it before opening the write transaction, using the shared
  // legacy display encoder's quoted nested string representation.
  auto quoted = persistence::legacy_display::display(Json::array({endpoint}).dump());
  if(!quoted || quoted->size() < 2 || quoted->front() != '[' || quoted->back() != ']') return error("input", 1, 0, s::Extent::not_applied);
  auto label = quoted->substr(1, quoted->size() - 2);
  std::error_code ec;
  auto directory = std::filesystem::canonical(std::move(root), ec);
  if(ec || !std::filesystem::is_directory(directory, ec) || ec) return error("root", 1, ec.value(), s::Extent::not_applied);
  auto database = directory / "pal.sqlite3";
  if(!std::filesystem::is_regular_file(database, ec) || ec) return error("database", 1, ec.value(), s::Extent::not_applied);
  auto acquired = RuntimeRootLease::acquire(directory.string());
  if(auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired))
    return error("root_lock", static_cast<int>(fault->code), fault->system, s::Extent::not_applied, fault->cleanup, fault->directory_cleanup);
  auto lease = std::get<RuntimeRootLease>(std::move(acquired));
  if(auto marker = lease.endpoint_migration_fence())
    return error("endpoint_migration", static_cast<int>(marker->code), marker->system, s::Extent::not_applied, lease.close());
  auto outcome = e::erase_persisted(database.string(), std::move(endpoint));
  auto cleanup = lease.close();
  if(auto* fault = std::get_if<e::EraseFault>(&outcome)) return erase_error(std::move(*fault), cleanup);
  auto receipt = std::get<e::EraseReceipt>(std::move(outcome));
  if(!cleanup.ok()) return error("lease_close", 1, 0, receipt.storage.extent, cleanup);
  std::string output = "LLM endpoint " + label + " deleted. Stored credential material was preserved.\n";
  if(receipt.active_cleared) output += "The active endpoint was cleared. Select another endpoint explicitly with /model.\n";
  // This standalone command holds the offline lease. The existing live
  // control route remains separate; no model is activated by this write.
  output += "A running Pal can load the change with /refresh_llm_endpoint; a new process loads it automatically.\n";
  if(std::fwrite(output.data(), 1, output.size(), stdout) != output.size() || std::fflush(stdout) == EOF)
    return error("output", 1, errno, receipt.storage.extent);
  return 0;
}
int add_endpoint(std::string root, std::string declaration) {
  constexpr std::size_t limit = 1024 * 1024;
  if(declaration.empty() || declaration.find('\0') != declaration.npos) return error("input", 1, 0, s::Extent::not_applied);
  persistence::Descriptor file(::open(declaration.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  struct stat info{};
  if(!file.valid() || ::fstat(file.get(), &info) || !S_ISREG(info.st_mode) || info.st_size < 0 || static_cast<std::uint64_t>(info.st_size) > limit)
    return error("input", 1, 0, s::Extent::not_applied);
  std::string data;
  data.reserve(static_cast<std::size_t>(info.st_size));
  char buffer[4096];
  for(;;) {
    auto count = ::read(file.get(), buffer, sizeof(buffer));
    if(count < 0 && errno == EINTR) continue;
    if(count < 0 || static_cast<std::size_t>(count) > limit - data.size()) return error("input", 1, 0, s::Extent::not_applied);
    if(!count) break;
    data.append(buffer, static_cast<std::size_t>(count));
  }
  if(auto code = file.close()) return error("input_close", 1, code, s::Extent::not_applied);
  std::error_code ec;
  auto directory = std::filesystem::canonical(std::move(root), ec);
  if(ec || !std::filesystem::is_directory(directory, ec) || ec) return error("root", 1, ec.value(), s::Extent::not_applied);
  auto database = directory / "pal.sqlite3";
  if(!std::filesystem::is_regular_file(database, ec) || ec) return error("database", 1, ec.value(), s::Extent::not_applied);
  auto acquired = RuntimeRootLease::acquire(directory.string());
  if(auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired))
    return error("root_lock", static_cast<int>(fault->code), fault->system, s::Extent::not_applied, fault->cleanup, fault->directory_cleanup);
  auto lease = std::get<RuntimeRootLease>(std::move(acquired));
  if(auto marker = lease.endpoint_migration_fence())
    return error("endpoint_migration", static_cast<int>(marker->code), marker->system, s::Extent::not_applied, lease.close());
  auto outcome = e::insert_persisted(database.string(), std::move(data));
  auto cleanup = lease.close();
  if(auto* fault = std::get_if<e::InsertFault>(&outcome)) {
    static constexpr std::string_view stages[] = {"input", "open", "begin", "catalogue", "exists", "endpoint", "verify", "commit"};
    auto output = Json{{"status", "error"},
                       {"stage", stages[static_cast<unsigned>(fault->stage)]},
                       {"storage_code", static_cast<int>(fault->storage.code)},
                       {"sqlite_code", fault->storage.sqlite_code},
                       {"cleanup_code", fault->storage.cleanup_code},
                       {"extent", static_cast<int>(fault->storage.extent)},
                       {"package_cleanup", cleanup.package},
                       {"root_cleanup", cleanup.root}}
                      .dump();
    std::fprintf(stderr, "pal-native llm: %s\n", output.c_str());
    return 2;
  }
  auto receipt = std::get<e::InsertReceipt>(std::move(outcome));
  if(!cleanup.ok()) return error("lease_close", 1, 0, receipt.storage.extent, cleanup);
  constexpr std::string_view output = "LLM endpoint declaration inserted. Active selection and stored credentials were unchanged.\n"
                                      "Model image admission and access are not verified by this operation.\n";
  if(std::fwrite(output.data(), 1, output.size(), stdout) != output.size() || std::fflush(stdout) == EOF)
    return error("output", 1, errno, receipt.storage.extent);
  return 0;
}

}
