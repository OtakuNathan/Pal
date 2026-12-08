#pragma once
#include "embedding_identity.hpp"
#include "pal_native/json_tokens.hpp"
#include <curl/curl.h>
#include <memory>

namespace pal::native_v1::memory::embedding_plan {
namespace l3 = l3_inventory;
enum class Code { invalid_patch, invalid_url, identity };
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
inline Outcome prepare(config::RuntimeConfig source, std::string patch) {
  auto members = ir::split_json_object_strict(patch);
  auto* fields = std::get_if<ir::JsonObjectMembers>(&members);
  if(!fields || fields->empty()) return Code::invalid_patch;
  auto target = source;
  for(auto& member : *fields) {
    auto parsed = ir::parse_json(member.value);
    auto* value = std::get_if<ir::Json>(&parsed);
    if(!value) return Code::invalid_patch;
    if(member.key == "remote_base_urls") {
      if(!value->is_array()) return Code::invalid_patch;
      std::vector<std::string> urls;
      for(auto& row : *value) {
        if(!row.is_string()) return Code::invalid_patch;
        auto text = row.get<std::string>();
        if(!http_url(text)) return Code::invalid_url;
        urls.push_back(std::move(text));
      }
      target.embedding_ollama_remote_base_urls = std::move(urls);
      continue;
    }
    if(!value->is_string()) return Code::invalid_patch;
    auto text = value->get<std::string>();
    if(text.empty()) return Code::invalid_patch;
    if(member.key == "model_name") target.embedding_ollama_model_name = std::move(text);
    else if(member.key == "model_revision") target.embedding_model_revision = std::move(text);
    else if(member.key == "text_processing_version") target.embedding_text_processing_version = std::move(text);
    else if(member.key == "local_base_url") {
      if(!http_url(text)) return Code::invalid_url;
      target.embedding_ollama_local_base_url = std::move(text);
    } else return Code::invalid_patch;
  }
  auto before = embedding_identity::from_configuration(std::move(source)), after = embedding_identity::from_configuration(std::move(target));
  if(!before || !after) return Code::identity;
  bool changed = before->provider != after->provider || before->model != after->model || before->revision != after->revision ||
                 before->processing != after->processing || before->fingerprint != after->fingerprint;
  return Plan{std::move(*before), std::move(*after), changed};
}
}
