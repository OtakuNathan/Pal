#pragma once
#include "turn_table.hpp"

namespace pal::native_v1::history {
// A canonical compact operation owns one contiguous wire input. Preserve a separate
// budget/compatibility view only when filtering local metadata changed the IR.
struct FrozenCompactInput {
  TableOutcome outcome{};
  std::vector<std::string> ids{};
  ProjectionFacts facts{};
  ir::MessageBatch wire{}, raw{};
};
template <class CheckWindow> inline std::variant<ir::Message, TableOutcome> compact_continuity(ir::Message const& seed, CheckWindow check_window) {
  ir::Message value;
  value.message_id = "continuity:" + seed.message_id;
  value.semantic_kind = "conversation_continuity";
  value.prompt_region = ir::Region::settled_history;
  value.metadata["continuity_id"] = seed.message_id;
  if(seed.replay && seed.replay->payload.contains("_pal_compaction")) {
    if(!check_window(*seed.replay)) return TableOutcome{TableCode::unsupported, "legacy compact window requires validation"};
    value.role = ir::Role::assistant;
    value.replay = seed.replay;
  } else {
    std::string text;
    for(auto const& part : seed.parts) {
      if(auto* p = std::get_if<ir::Text>(&part)) text += p->text;
      else if(auto* r = std::get_if<ir::ToolResult>(&part)) text += r->content;
      else if(std::holds_alternative<ir::ArtifactRef>(part)) return TableOutcome{TableCode::unsupported, "compact seed requires artifact exposure"};
    }
    auto [start, size] = utf8::trim_extent(text);
    text.erase(start + size);
    text.erase(0, start);
    if(!text.starts_with("<conversation_summary") && !text.starts_with("<compact_context"))
      text = "<conversation_summary>\n" + text + "\n</conversation_summary>";
    text += "\n\n";
    value.parts.emplace_back(ir::Text{std::move(text)});
    value.metadata["continuity_part_index"] = 0;
  }
  return value;
}
template <class CheckWindow>
inline FrozenCompactInput project_frozen_compact(FrozenSpanPin pin, std::string fallback_stable, bool require_full_cut, CheckWindow check_window) {
  if(!pin.value) return {{TableCode::invalid, "missing frozen compact source"}};
  ir::Json const* stable = nullptr;
  std::size_t count = 0;
  for(auto const& turn : pin.value->turns) {
    if(!turn.header) return {{TableCode::invalid, "compact source header unavailable"}};
    count += turn.messages.size();
    auto const& meta = turn.header->metadata;
    auto context = meta.find("prompt_context_state");
    if(context == meta.end()) continue;
    if(!context->is_object()) return {{TableCode::unsupported, "legacy compact context"}};
    auto preamble = context->find("stable");
    if(preamble != context->end() && visibility::truthy(*preamble)) stable = &*preamble;
  }
  ir::Json fallback;
  if(!stable) {
    auto parsed = ir::parse_json(fallback_stable);
    if(auto* e = std::get_if<ir::Error>(&parsed)) return {table_error(*e)};
    fallback = std::get<ir::Json>(std::move(parsed));
    stable = &fallback;
  }
  auto decoded = ir::decode_messages(*stable);
  if(std::holds_alternative<ir::Error>(decoded)) return {{TableCode::unsupported, "compact preamble requires compatibility decoding"}};
  auto const& preamble = *std::get<ir::MessageBatch>(decoded);
  count += preamble.size();
  FrozenCompactInput out;
  std::vector<ir::Message> wire;
  std::optional<std::vector<ir::Message>> raw;
  wire.reserve(count);
  out.ids.reserve(count);
  auto append = [&](ir::Message const& message) -> TableOutcome {
    if(message.instruction_scope != ir::Scope::persistent) return {TableCode::unsupported, "scoped compact preamble"};
    auto projected = TurnTable::wire_projection(message, message.prompt_region, out.facts);
    if(auto* error = std::get_if<TableOutcome>(&projected)) return *error;
    auto value = std::get<ir::Message>(std::move(projected));
    if(!raw && value.metadata.size() != message.metadata.size()) {
      raw.emplace();
      raw->reserve(count);
      raw->insert(raw->end(), wire.begin(), wire.end());
    }
    if(raw) raw->push_back(message);
    wire.push_back(std::move(value));
    out.ids.push_back(message.message_id);
    return {};
  };
  for(auto const& message : preamble)
    if(auto status = append(message); !status) return {status};
  for(auto const& turn : pin.value->turns) {
    auto const& meta = turn.header->metadata;
    std::set<std::string, std::less<>> excluded;
    if(auto context = meta.find("prompt_context_state"); context != meta.end()) {
      auto values = context->find("excluded");
      if(values != context->end()) {
        if(!values->is_array()) return {{TableCode::unsupported, "legacy compact exclusions"}};
        for(auto const& id : *values) {
          if(!id.is_string()) return {{TableCode::unsupported, "legacy compact exclusion identity"}};
          excluded.insert(id.get<std::string>());
        }
      }
    }
    for(std::size_t i = 0; i < turn.messages.size(); ++i) {
      auto const& message = turn.messages.at(i);
      if(excluded.contains(message.message_id) || message.instruction_scope == ir::Scope::next_user_message) continue;
      auto const& metadata = message.metadata;
      auto authored = metadata.find("pal_authored");
      if(message.semantic_kind == "pal_prompt_context" && authored != metadata.end() && visibility::truthy(*authored)) {
        auto key = metadata.find("context_key");
        if(key != metadata.end() && *key == "reference:memory.prompt.default:memory_current_summary:Conversation summary") continue;
        auto scope = metadata.find("scope_turn_id");
        if(message.role == ir::Role::developer && (scope == metadata.end() || *scope != "")) continue;
      }
      if(message.semantic_kind == "runtime_context_summary") {
        auto continuity = compact_continuity(message, check_window);
        if(auto* error = std::get_if<TableOutcome>(&continuity)) return {*error};
        if(auto status = append(std::get<ir::Message>(continuity)); !status) return {status};
      } else if(auto status = append(message); !status) return {status};
    }
  }
  if(require_full_cut && wire.size() != count) return {{TableCode::unsupported, "semantic compact requires complete frozen source"}};
  auto sealed = ir::NativeValues::seal_messages(std::move(wire));
  if(auto* e = std::get_if<ir::Error>(&sealed)) return {table_error(*e)};
  out.wire = std::get<ir::MessageBatch>(std::move(sealed));
  out.raw = out.wire;
  if(raw) {
    auto logical = ir::NativeValues::seal_messages(std::move(*raw));
    if(auto* e = std::get_if<ir::Error>(&logical)) return {table_error(*e)};
    out.raw = std::get<ir::MessageBatch>(std::move(logical));
  }
  return out;
}
inline TableRead read_compact_input(ir::MessageBatch batch) {
  if(!batch) return {{TableCode::invalid, "missing compact input"}, {}};
  auto encoded = ir::encode_messages(batch);
  if(auto* e = std::get_if<ir::Error>(&encoded)) return {table_error(*e), {}};
  return {{}, std::get<ir::Json>(encoded).dump()};
}
} // namespace pal::native_v1::history
