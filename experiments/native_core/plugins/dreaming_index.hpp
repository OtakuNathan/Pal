#pragma once
#include "dreaming_image.hpp"
#include "../bootstrap/offline_embedding.hpp"
namespace pal::native_v1::dreaming::index {
using Json = nlohmann::json;
namespace b = bootstrap;
namespace o = memory::ollama;
namespace oe = b::offline_embedding;
inline Receipt failure(std::string message) noexcept { return {Status::unavailable, std::move(message)}; }
inline std::unique_ptr<oe::Image> load(Json const& request, b::ReviewEmbeddingConfiguration settings = {}) noexcept {
  if(!request.contains("root") || !request["root"].is_string() || !request.contains("generation") || !request["generation"].is_string()) return {};
  auto root = request["root"].get<std::string>();
  if(root.empty() || root.front() != '/' || root.find('\0') != std::string::npos) return {};
  Dl_info here{};
  if(!dladdr(reinterpret_cast<void const*>(&load), &here) || !here.dli_fname) return {};
  auto path = std::filesystem::path(here.dli_fname).parent_path() / "sqlite_vec_l3.so";
  return oe::Image::load(path.string(), {std::move(root), "sqlite_vec_l3", request["generation"].get<std::string>(), std::move(settings)});
}
inline Receipt refresh(Json request) noexcept {
  auto& cfg = request["embedding"];
  if(!request["root"].is_string() || !request["generation"].is_string() || !cfg.is_array() || cfg.size() != 9 || !cfg[0].is_string() || !cfg[1].is_string() ||
     !cfg[2].is_string() || !cfg[3].is_string() || !cfg[4].is_string() || !cfg[5].is_array() || !cfg[6].is_number() || !cfg[7].is_number() ||
     !cfg[8].is_number())
    return {Status::invalid, "Invalid Dreaming embedding configuration"};
  for(auto& url : cfg[5])
    if(!url.is_string()) return {Status::invalid, "Invalid Dreaming embedding endpoint"};
  b::ReviewEmbeddingConfiguration settings{cfg[0].get<std::string>(), cfg[1].get<std::string>(), cfg[2].get<std::string>(),
                                           cfg[3].get<std::string>(), cfg[4].get<std::string>(), cfg[5].get<std::vector<std::string>>(),
                                           cfg[6].get<double>(),      cfg[7].get<double>(),      cfg[8].get<double>()};
  auto plan = b::ollama_query::plan_for(settings);
  auto* routes = std::get_if<o::Routes>(&plan);
  if(!routes || routes->targets.empty()) return failure("Dreaming embedding route unavailable");
  auto image = load(request, std::move(settings));
  if(!image) return failure("Dreaming SQLite image unavailable");
  // Only unpublished generations pass the SQLite image's private checks.
  // End the read transaction before IO. Publication checks each row again.
  for(;;) {
    auto batch = image->private_pending(8);
    if(!batch) return failure("Dreaming private index queue unavailable");
    if(batch->rows.empty()) return {Status::ok, {}};
    std::vector<std::string> inputs;
    for(auto& row : batch->rows) inputs.push_back(std::move(row.text));
    auto response = oe::drive([&](o::PoolAccess pool, std::unique_ptr<oe::Receiver> reply) {
      o::submit(std::move(pool), std::move(*routes), std::move(inputs), {}, batch->dimension, std::move(reply));
    });
    if(!response.routes || !response.result) return failure("Dreaming embedding transport receipt unavailable");
    *routes = std::move(*response.routes);
    auto* vectors = std::get_if<b::RefreshVectors>(&*response.result);
    auto error = b::ollama_query::reason(*response.result);
    if(!vectors && error.empty()) return failure("Unexpected Dreaming embedding receipt");
    auto written = image->private_publish(std::move(*batch), vectors ? std::move(*vectors) : b::RefreshVectors{}, std::move(error));
    if(written.code != memory::index_refresh::Code::completed) return failure(written.diagnostic);
    auto summary = Json::parse(written.state, nullptr, false);
    if(!summary.is_object() || !summary["refreshed"].is_number_unsigned()) return failure("Invalid Dreaming index receipt");
    if(summary["refreshed"] == 0) return {Status::ok, std::move(written.state)};
  }
}
}
