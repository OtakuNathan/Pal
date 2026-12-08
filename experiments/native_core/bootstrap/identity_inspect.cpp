#include "../identity/service.hpp"
#include "pal_native/json_values.hpp"
#include <cstdio>
#include <filesystem>

namespace pal::native_v1::bootstrap {
namespace {
using Json = nlohmann::ordered_json;
using namespace identity;
bool valid(std::optional<std::string> const& text) { return !text || ir::valid_utf8(*text); }
std::optional<std::string> persona_json(std::optional<Persona> value) {
  if(!value) return "null";
  auto& p = *value;
  if(!ir::valid_utf8(p.id) || !ir::valid_utf8(p.name) || !ir::valid_utf8(p.language) || !valid(p.vibe) || !valid(p.tone)) return {};
  for(auto const& policy : p.policies)
    if(!ir::valid_utf8(policy)) return {};
  return Json{{"persona_id", std::move(p.id)},
              {"display_name", std::move(p.name)},
              {"language", std::move(p.language)},
              {"vibe", p.vibe ? Json(std::move(*p.vibe)) : Json(nullptr)},
              {"tone", p.tone ? Json(std::move(*p.tone)) : Json(nullptr)},
              {"core_policy", std::move(p.policies)}}
      .dump();
}
std::optional<std::string> preferences_json(std::optional<Preferences> value) {
  if(!value) return "null";
  auto& p = *value;
  if(!ir::valid_utf8(p.id) || !valid(p.style) || !valid(p.timezone)) return {};
  auto out = Json{{"preference_id", std::move(p.id)},
                  {"style_preference", p.style ? Json(std::move(*p.style)) : Json(nullptr)},
                  {"timezone", p.timezone ? Json(std::move(*p.timezone)) : Json(nullptr)}}
                 .dump();
  out.pop_back();
  out += ",\"preferences_blob\":{";
  bool first = true;
  // The profile codec already validated these legacy JSON spans, including
  // integer spellings beyond uint64. Do not round them through a double or
  // substitute their human prompt display strings for the actual values.
  for(auto& entry : p.entries) {
    if(!ir::valid_utf8(entry.key)) return {};
    if(!first) out += ',';
    first = false;
    out += Json(std::move(entry.key)).dump();
    out += ':';
    out += entry.encoded_value;
  }
  out += "}}";
  return out;
}
int inspect_error(StorageReply failure, bool json) {
  auto output = Json{{"status", "error"},
                     {"source", "persisted"},
                     {"error", "identity inspection refused"},
                     {"storage_code", static_cast<int>(failure.code)},
                     {"sqlite_code", failure.sqlite_code},
                     {"cleanup_code", failure.cleanup_code},
                     {"extent", static_cast<int>(failure.extent)}}
                    .dump();
  auto* stream = json ? stdout : stderr;
  std::fputs(output.c_str(), stream);
  std::fputc('\n', stream);
  return 2;
}
}
int inspect_identity(std::string root, bool json) {
  // Inspection observes a coherent persisted read, not the live prompt
  // epoch, and never provisions defaults or updates a resident projection.
  std::error_code ec;
  auto path = std::filesystem::canonical(std::move(root), ec) / "pal.sqlite3";
  if(ec || !std::filesystem::is_regular_file(path, ec) || ec) return inspect_error({StorageCode::unavailable}, json);
  ResidentIdentityOwner owner;
  auto opened = owner.configure(path.string(), Access::read_only);
  if(!opened) return inspect_error(std::move(opened), json);
  auto reply = owner.apply(RefreshIdentity{});
  if(!reply.storage) return inspect_error(std::move(reply.storage), json);
  auto has_persona = bool(reply.snapshot.persona), has_preferences = bool(reply.snapshot.preferences);
  auto persona = persona_json(std::move(reply.snapshot.persona)), preferences = preferences_json(std::move(reply.snapshot.preferences));
  if(!persona || !preferences) return inspect_error({StorageCode::invalid}, json);
  // Build the complete result before the first write; failure never emits
  // an incomplete success document. Opaque profile values preserve spelling.
  std::string output = "{\"status\":\"ok\",\"source\":\"persisted\",\"activation\":\"not_requested\",\"state\":{\"has_persona\":";
  output += has_persona ? "true" : "false";
  output += ",\"has_preferences\":";
  output += has_preferences ? "true" : "false";
  output += ",\"persona\":" + *persona + ",\"preferences\":" + *preferences + "}}";
  if(std::puts(output.c_str()) < 0 || std::fflush(stdout) == EOF) return 2;
  return 0;
}
}
