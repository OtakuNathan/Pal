#pragma once
#include "command_lexer.hpp"

namespace pal::native_v1::control {
// Provider-neutral input facts from the existing human ingress path.
// The parser never observes model tools, callbacks or credentials.
struct HumanCommandInput {
  std::string event_kind, source_kind, name, text, raw_text;
  bool argv_present = false;
  std::vector<std::string> arguments;
};
inline CommandLexeme lex_human_event(HumanCommandInput input) {
  if(input.event_kind != "slash_command" || input.source_kind != "channel") return {};
  input.name = trim(std::move(input.name));
  if(input.argv_present && !input.name.empty()) {
    auto parsed = explicit_command({input.name, std::move(input.arguments), {}});
    if(!input.text.empty()) parsed.raw = trim(std::move(input.text));
    else if(!input.raw_text.empty()) parsed.raw = trim(std::move(input.raw_text));
    else {
      parsed.raw = "/" + input.name;
      for(auto& arg : parsed.arguments) {
        parsed.raw += ' ';
        parsed.raw += arg;
      }
    }
    return parsed;
  }
  return lex_command(input.text.empty() ? std::move(input.name) : std::move(input.text));
}
}
