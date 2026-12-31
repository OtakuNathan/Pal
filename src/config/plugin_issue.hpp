#pragma once
#include "plugin_roster.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::config::plugins {
inline std::string_view issue_code(RosterStage stage) noexcept {
  using enum RosterStage;
  switch(stage) {
  case directory:
    return "invalid_directory";
  case file:
    return "manifest_unreadable";
  case syntax:
    return "manifest_syntax";
  case declaration:
    return "invalid_declaration";
  case duplicate:
    return "duplicate_identity";
  case removal_record:
    return "invalid_removal_record";
  case dependency_cycle:
    return "dependency_cycle";
  case preferences:
    return "preferences_unavailable";
  case unsupported:
    return "unsupported_interface";
  case descriptor:
    return "invalid_descriptor";
  }
  return "invalid_manifest";
}
// A location is diagnostic data, never an identity or a source of grants.
inline ir::Json issue_json(Issue const* issue) {
  auto key = issue->location;
  if(!utf8::valid_utf8(key)) {
    constexpr std::string_view digits = "0123456789abcdef";
    key.assign("bytes:");
    for(auto c : issue->location) {
      auto b = static_cast<unsigned char>(c);
      key.push_back(digits[b >> 4]);
      key.push_back(digits[b & 15]);
    }
  }
  auto const* f = &issue->fault;
  return {{"name", "@" + key},
          {"display_name", "Unknown Plugin"},
          {"plugin_id", nullptr},
          {"location", key},
          {"source", issue->channel                     ? "channel"
                     : f->source == Source::third_party ? "third_party"
                                                        : "first_party"},
          {"present", true},
          {"available", false},
          {"enabled", nullptr},
          {"attached", false},
          {"lifecycle_state", "invalid_manifest"},
          {"code", issue_code(f->stage)},
          {"system", f->system},
          {"line", f->line},
          {"column", f->column}};
}
inline ir::Json issue_list(Issues const* issues) {
  ir::Json out = ir::Json::array();
  for(auto item = issues->cbegin(); item != issues->cend(); ++item) out.push_back(issue_json(&*item));
  return out;
}
}
