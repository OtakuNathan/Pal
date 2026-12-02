#pragma once
#include "prompt_context.hpp"
#include "table_outcome.hpp"

namespace pal::native_v1::history {
// Exact subset of the legacy left_span_stamp spelling. Other shapes retain
// the portable spelling, including CPython's Unicode printability rules.
inline TableOutcome append_text_stamp(std::string& lines, std::string& scratch, ir::Message const& message) {
  if(message.state != ir::State::complete || message.prompt_region != ir::Region::unspecified || message.instruction_scope != ir::Scope::persistent ||
     message.replay || !message.metadata.empty() || message.parts.size() != 1)
    return {TableCode::unsupported, "portable compact message spelling required"};
  auto* part = std::get_if<ir::Text>(&message.parts.front());
  if(!part) return {TableCode::unsupported, "portable compact part spelling required"};
  scratch.clear();
  switch(message.role) {
  case ir::Role::user:
    scratch = "user";
    break;
  case ir::Role::assistant:
    scratch = "assistant";
    break;
  case ir::Role::system:
    scratch = "system";
    break;
  case ir::Role::developer:
    scratch = "developer";
    break;
  case ir::Role::tool:
    scratch = "tool";
    break;
  }
  scratch += "|complete|(TextPartIR(text=";
  auto const& text = part->text;
  char quote = text.find('\'') != text.npos && text.find('"') == text.npos ? '"' : '\'';
  scratch += quote;
  constexpr char hex[] = "0123456789abcdef";
  std::size_t literal = 0;
  for(std::size_t i = 0; i < text.size(); ++i) {
    auto c = static_cast<unsigned char>(text[i]);
    if(c >= 32 && c < 127 && c != quote && c != '\\') continue;
    if(c >= 128) return {TableCode::unsupported, "portable compact Unicode spelling required"};
    scratch.append(text, literal, i - literal);
    literal = i + 1;
    if(c == '\n') scratch += "\\n";
    else if(c == '\t') scratch += "\\t";
    else if(c == '\r') scratch += "\\r";
    else if(c < 32 || c == 127) {
      scratch += "\\x";
      scratch += hex[c >> 4];
      scratch += hex[c & 15];
    } else {
      scratch += '\\';
      scratch += static_cast<char>(c);
    }
  }
  scratch.append(text, literal, std::string::npos);
  scratch += quote;
  scratch += "),)|";
  scratch += message.semantic_kind;
  scratch += "|unspecified|None|mappingproxy({})|persistent";
  auto hashed = prompt_context::digest(scratch);
  if(auto* e = std::get_if<prompt_context::Failure>(&hashed)) return {TableCode::plan, e->diagnostic};
  lines += '\n';
  lines += message.message_id;
  lines += ':';
  lines += std::get<std::string>(hashed);
  return {};
}
}
