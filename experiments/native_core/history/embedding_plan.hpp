#pragma once
#include "embedding_identity.hpp"
#include "embedding_configuration.hpp"
#include <curl/curl.h>
#include <memory>

namespace pal::native_v1::memory::embedding_plan {
namespace l3 = l3_inventory;
enum class Code { invalid_patch, invalid_url, identity, unrenderable };
struct Plan {
  l3::EmbeddingIdentity source, target;
  bool reembedding;
};
using Outcome = std::variant<Plan, Code>;

// URL parsing only; curl_url never connects to the configured provider.
inline bool http_url(std::string value) {
  if(value.find('\0') != value.npos) return false;
  std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
  if(!url || curl_url_set(url.get(), CURLUPART_URL, value.c_str(), CURLU_DISALLOW_USER) != CURLUE_OK) return false;
  char* scheme = nullptr;
  auto code = curl_url_get(url.get(), CURLUPART_SCHEME, &scheme, 0);
  std::unique_ptr<char, decltype(&curl_free)> owned(scheme, curl_free);
  return code == CURLUE_OK && scheme && (std::string_view(scheme) == "http" || std::string_view(scheme) == "https");
}

// No generation, provider or storage mutation. Calculate both identities
// through the same configuration identity owner used by L3 inspection.
inline Outcome prepare(std::string source, std::string patch) {
  auto edits = embedding_configuration::decode(std::move(patch));
  if(!edits) return Code::invalid_patch;
  for(auto const& edit : *edits) {
    if(edit.field == config::EmbeddingField::remote_base_urls) {
      for(auto const& url : std::get<std::vector<std::string>>(edit.value))
        if(!http_url(url)) return Code::invalid_url;
    } else if(edit.field == config::EmbeddingField::local_base_url && !http_url(std::get<std::string>(edit.value))) return Code::invalid_url;
  }
  auto loaded = config::parse_runtime_config(source);
  if(loaded.code != config::LoadCode::loaded) return Code::unrenderable;
  auto rendered = config::render_embedding_config(std::move(source), std::move(*edits));
  auto* next = std::get_if<config::EmbeddingRender>(&rendered);
  if(!next) return Code::unrenderable;
  auto before = embedding_identity::from_configuration(std::move(loaded.value));
  auto after = embedding_identity::from_configuration(std::move(next->configuration));
  if(!before || !after) return Code::identity;
  bool changed = before->provider != after->provider || before->model != after->model || before->revision != after->revision ||
                 before->processing != after->processing || before->fingerprint != after->fingerprint;
  return Plan{std::move(*before), std::move(*after), changed};
}
}
