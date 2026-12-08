#include "runtime_root_lease.hpp"
#include "../history/l3_inventory.hpp"
#include <cstdio>
#include <filesystem>

namespace pal::native_v1::bootstrap {
namespace {
namespace l3 = memory::l3_inventory;
using Json = ir::Json;
int failure(std::string_view stage, int code = 0, int system = 0, int sqlite = 0, RuntimeLeaseCleanup lease = {}, int cleanup = 0) {
  auto report = Json{{"status", "error"},
                     {"stage", stage},
                     {"code", code},
                     {"system", system},
                     {"sqlite", sqlite},
                     {"cleanup", cleanup},
                     {"package_cleanup", lease.package},
                     {"root_cleanup", lease.root}}
                    .dump();
  std::fprintf(stderr, "pal-native memory: %s\n", report.c_str());
  return 2;
}
Json inventory(l3::Inventory value) {
  Json errors = Json::array();
  for(auto& row : value.recent)
    errors.push_back(Json{{"embedding_id", std::move(row.embedding)},
                          {"document_id", std::move(row.document)},
                          {"embedding_kind", std::move(row.kind)},
                          {"provider_id", std::move(row.provider)},
                          {"model_name", std::move(row.model)},
                          {"last_error", row.error ? Json(std::move(*row.error)) : Json(nullptr)},
                          {"updated_at", std::move(row.updated_at)}});
  return Json{{"fact_count", value.facts},
              {"case_count", value.cases},
              {"topic_count", value.topics},
              {"embedding_count", value.embeddings},
              {"ready_embeddings", value.ready},
              {"pending_embeddings", value.pending},
              {"stale_embeddings", value.stale},
              {"failed_embeddings", value.failed},
              {"retryable_embeddings", value.retryable()},
              {"recent_embedding_errors", std::move(errors)}};
}
Json embedding_identity(l3::EmbeddingIdentity value) {
  return Json{{"provider_id", std::move(value.provider)},
              {"model_name", std::move(value.model)},
              {"model_revision", value.revision ? Json(std::move(*value.revision)) : Json(nullptr)},
              {"text_processing_version", std::move(value.processing)},
              {"configuration_fingerprint", std::move(value.fingerprint)}};
}

}
int inspect_memory(std::string root, std::optional<std::string> provider) {
  if(provider && *provider != "sqlite_vec_l3") return failure("provider");
  std::error_code ec;
  auto directory = std::filesystem::canonical(std::move(root), ec);
  if(ec || !std::filesystem::is_directory(directory, ec) || ec) return failure("root", 0, ec.value());
  if(!std::filesystem::is_regular_file(directory / "pal.sqlite3", ec) || ec) return failure("database", 0, ec.value());
  auto acquired = RuntimeRootLease::acquire(directory.string());
  if(auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired))
    return failure("root_lock", static_cast<int>(fault->code), fault->system, 0, fault->cleanup, fault->directory_cleanup);
  auto lease = std::get<RuntimeRootLease>(std::move(acquired));
  config::Owner configuration((directory / "config.toml").string());
  auto config = configuration.read();
  if(config.code != config::LoadCode::loaded && config.code != config::LoadCode::missing)
    return failure("configuration", static_cast<int>(config.code), 0, 0, lease.close());
  auto outcome = l3::inspect(directory.string(), lease.directory(), std::move(config.value));
  auto cleanup = lease.close();
  if(auto* fault = std::get_if<l3::Fault>(&outcome)) {
    constexpr std::string_view stages[] = {"catalogue", "binding", "generation", "readers", "inventory", "migration", "identity", "close"};
    return failure(stages[static_cast<unsigned>(fault->stage)], 0, fault->system, fault->sqlite, cleanup, fault->cleanup);
  }
  if(!cleanup.ok()) return failure("lease_close", 0, 0, 0, cleanup);
  auto value = std::get<l3::Snapshot>(std::move(outcome));
  auto state = Json{{"provider_id", "sqlite_vec_l3"},
                    {"mounted", false},
                    {"source", "offline_storage"},
                    {"generation_id", std::move(value.generation)},
                    {"embedding_identity", embedding_identity(std::move(value.embedding_identity))},
                    {"inventory", inventory(std::move(value.counts))}}
                   .dump(2);
  // Migration is a raw, strict JSON object projection, so exact arbitrary
  // width values never take a round trip through a native floating number.
  // Keep the established readable JSON output at the human CLI edge.
  state.resize(state.size() - 2);
  state += ",\n  \"migration\": " + value.migration + "\n}";
  std::string output = "{\n  \"status\": \"ok\",\n  \"activation\": \"on_start\",\n  \"state\": ";
  for(char c : state) {
    output += c;
    if(c == '\n') output += "  ";
  }
  output += "\n}\n";
  if(std::fwrite(output.data(), 1, output.size(), stdout) != output.size() || std::fflush(stdout) == EOF) return failure("output", 0, errno);
  return 0;
}
}
