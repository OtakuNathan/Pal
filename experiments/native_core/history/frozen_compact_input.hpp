#pragma once
#include "turn_table.hpp"

namespace pal::native_v1::history {
// A canonical compact operation retains the visible ranges of its sealed source. Preserve a separate
// budget/compatibility view only when filtering local metadata changed the IR.
struct FrozenCompactInput {
  TableOutcome outcome{};
  std::vector<std::string> ids{};
  ProjectionFacts facts{};
  ir::FrozenInput wire{}, raw{};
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
  auto preamble = std::get<ir::MessageBatch>(std::move(decoded));
  count += preamble->size();
  FrozenCompactInput out;
  std::vector<ir::MessageSlice> wire, raw;
  out.ids.reserve(count);
  auto retain = [](auto& slices, ir::MessageBatch const& owner, std::size_t index) -> TableOutcome {
    if(!slices.empty() && slices.back().extend(owner, index)) return {};
    auto range = ir::MessageSlice::select(owner, index, 1);
    if(auto* error = std::get_if<ir::Error>(&range)) return table_error(*error);
    slices.push_back(std::get<ir::MessageSlice>(std::move(range)));
    return {};
  };
  auto append = [&](ir::MessageBatch const& owner, std::size_t index) -> TableOutcome {
    if(!owner || index >= owner->size()) return {TableCode::invalid, "invalid compact source range"};
    auto const& message = (*owner)[index];
    if(message.instruction_scope != ir::Scope::persistent) return {TableCode::unsupported, "scoped compact preamble"};
    auto normalized = TurnTable::wire_needs_normalization(message, out.facts);
    if(auto* error = std::get_if<TableOutcome>(&normalized)) return *error;
    if(auto status = retain(raw, owner, index); !status) return status;
    if(std::get<bool>(normalized)) {
      std::vector<ir::Message> single;
      single.emplace_back(TurnTable::normalized_message(message));
      auto sealed = ir::NativeValues::seal_messages(std::move(single));
      if(auto* error = std::get_if<ir::Error>(&sealed)) return table_error(*error);
      if(auto status = retain(wire, std::get<ir::MessageBatch>(sealed), 0); !status) return status;
    } else if(auto status = retain(wire, owner, index); !status) return status;
    out.ids.push_back(message.message_id);
    return {};
  };
  for(std::size_t i = 0; i < preamble->size(); ++i)
    if(auto status = append(preamble, i); !status) return {status};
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
      if(message.semantic_kind == "runtime_context_summary" || i >= turn.messages.end - turn.messages.begin) {
        std::variant<ir::Message, TableOutcome> projected =
            message.semantic_kind == "runtime_context_summary" ? compact_continuity(message, check_window) : std::variant<ir::Message, TableOutcome>(message);
        if(auto* error = std::get_if<TableOutcome>(&projected)) return {*error};
        std::vector<ir::Message> single;
        single.emplace_back(std::get<ir::Message>(std::move(projected)));
        auto sealed = ir::NativeValues::seal_messages(std::move(single));
        if(auto* error = std::get_if<ir::Error>(&sealed)) return {table_error(*error)};
        if(auto status = append(std::get<ir::MessageBatch>(sealed), 0); !status) return {status};
      } else if(auto status = append(turn.messages.base, turn.messages.begin + i); !status) return {status};
    }
  }
  if(require_full_cut && out.ids.size() != count) return {{TableCode::unsupported, "semantic compact requires complete frozen source"}};
  bool same = wire == raw;
  auto projected = ir::NativeValues::seal_input(std::move(wire));
  if(auto* error = std::get_if<ir::Error>(&projected)) return {table_error(*error)};
  out.wire = std::get<ir::FrozenInput>(std::move(projected));
  if(same) out.raw = out.wire;
  else {
    auto logical = ir::NativeValues::seal_input(std::move(raw));
    if(auto* error = std::get_if<ir::Error>(&logical)) return {table_error(*error)};
    out.raw = std::get<ir::FrozenInput>(std::move(logical));
  }
  return out;
}
using CompactInputView = std::variant<ir::MessageBatch, ir::FrozenInput>;
template <class Visit> inline TableOutcome visit_compact_input(CompactInputView const& view, Visit visit) {
  if(auto* batch = std::get_if<ir::MessageBatch>(&view); batch && *batch) return visit(std::span<ir::Message const>(**batch));
  if(auto* input = std::get_if<ir::FrozenInput>(&view); input && *input) {
    for(auto const& slice : (*input)->slices)
      if(auto status = visit(slice.messages()); !status) return status;
    return {};
  }
  return {TableCode::invalid, "missing compact input"};
}
inline TableRead read_compact_input(CompactInputView view) {
  ir::Json encoded = ir::Json::array();
  auto status = visit_compact_input(view, [&](auto messages) -> TableOutcome {
    for(auto const& message : messages) {
      auto value = ir::encode_message(message);
      if(auto* e = std::get_if<ir::Error>(&value)) return table_error(*e);
      encoded.push_back(std::get<ir::Json>(std::move(value)));
    }
    return {};
  });
  if(!status) return {status, {}};
  return {{}, encoded.dump()};
}
inline TableIdRange compact_input_conversation_ids(CompactInputView view) {
  TableIdRange result;
  result.outcome = visit_compact_input(view, [&](auto messages) -> TableOutcome {
    for(auto const& m : messages)
      if(m.role != ir::Role::developer && m.role != ir::Role::system) result.ids.push_back(m.message_id);
    return {};
  });
  result.total = result.ids.size();
  return result;
}
} // namespace pal::native_v1::history
