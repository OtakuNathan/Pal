#pragma once
#include "memory_proposals.hpp"
#include <limits>
#include <set>
#include <vector>
#define SM_DEF "review_state_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::memory::review_state {
using Json = ir::Json;
using Phase = jacquard::ReviewStatePhase;
using S = Phase::State;
using E = Phase::Event;
enum class Code { ok, refused, malformed, invalid_version };
struct Reply {
  Code code = Code::ok;
  std::string diagnostic{}, state{};
  bool submit = false;
};
struct OwnerIdentity {
  bool present;
  std::string endpoint, chat, thread, user;
  bool user_bound;
};
struct OwnerCheck {
  OwnerIdentity saved, incoming;
};
struct PendingCandidate {
  bool completed;
  OwnerIdentity owner;
};
struct PendingQuery {
  OwnerIdentity incoming;
  std::vector<PendingCandidate> candidates;
};
struct Action {
  std::string revision, operation, candidate, field;
  std::optional<std::string> value{};
};
struct State {
  Json value;
  S phase;
  std::uint64_t revision;
};
inline Reply refused(std::string reason) { return {Code::refused, std::move(reason)}; }
inline Reply malformed() { return {Code::malformed, "invalid durable memory review state"}; }
inline std::optional<S> target(S state, E event) noexcept {
  auto edges = Phase::edges();
  for(std::size_t i = 0; i < Phase::kNumEdges; ++i)
    if(edges[i].from == state && edges[i].event == event) return edges[i].to;
  return {};
}
inline std::string_view spelling(S value) noexcept {
  switch(value) {
  case S::Reviewing:
    return "reviewing";
  case S::Authorized:
    return "authorized";
  case S::Failed:
    return "failed";
  case S::Completed:
    return "completed";
  }
  return "";
}
inline std::optional<S> phase(std::string value) {
  for(auto phase : {S::Reviewing, S::Authorized, S::Failed, S::Completed})
    if(value == spelling(phase)) return phase;
  return {};
}
inline bool field(Json const& value, char const* name, Json::value_t type) {
  auto found = value.find(name);
  return found != value.end() && found->type() == type;
}
inline bool strings(Json const& value) {
  return value.is_array() && std::ranges::all_of(value, [](auto const& item) { return item.is_string(); });
}
inline std::optional<Json> parsed(std::string raw) {
  auto result = ir::parse_json(raw);
  if(auto* value = std::get_if<Json>(&result)) return std::move(*value);
  return {};
}
inline std::optional<State> decode(std::string raw) {
  auto data = parsed(std::move(raw));
  if(!data || !data->is_object()) return {};
  for(auto key : {"batch_id", "status", "provider_id", "authorization", "error"})
    if(!field(*data, key, Json::value_t::string)) return {};
  for(auto key : {"source", "route", "result"})
    if(!field(*data, key, Json::value_t::object)) return {};
  for(auto key : {"drafts", "diagnostics"})
    if(!field(*data, key, Json::value_t::array)) return {};
  auto rev = data->find("revision");
  if(rev == data->end() || !rev->is_number_integer() || (!rev->is_number_unsigned() && rev->get<std::int64_t>() < 0)) return {};
  auto state = phase(data->at("status").get<std::string>());
  if(!state) return {};
  std::set<std::string, std::less<>> seen;
  for(auto const& draft : data->at("drafts")) {
    if(!draft.is_object() || !field(draft, "candidate_id", Json::value_t::string) || !field(draft, "decision", Json::value_t::string) ||
       !field(draft, "edited", Json::value_t::boolean) || !field(draft, "content", Json::value_t::object))
      return {};
    if(!seen.insert(draft.at("candidate_id").get<std::string>()).second) return {};
    auto const& decision = draft.at("decision");
    if(decision != "pending" && decision != "accepted" && decision != "skipped") return {};
    auto const& content = draft.at("content");
    for(auto key : {"kind", "title", "summary", "search_text", "source_excerpt"})
      if(!field(content, key, Json::value_t::string)) return {};
    auto topics = content.find("topics");
    if(topics == content.end() || !strings(*topics)) return {};
    if(content.at("kind") == "case") {
      auto star = content.find("star");
      if(star == content.end() || !star->is_object()) return {};
      for(auto key : proposal::star_fields)
        if(!field(*star, key, Json::value_t::string)) return {};
    } else if(content.at("kind") != "fact") return {};
  }
  auto revision = rev->get<std::uint64_t>();
  return State{std::move(*data), *state, revision};
}
inline bool advance(State& state, std::uint64_t count = 1) {
  if(state.revision > std::numeric_limits<std::uint64_t>::max() - count) return false;
  state.revision += count;
  state.value["revision"] = state.revision;
  return true;
}
inline bool transition(State& state, E event) {
  auto next = target(state.phase, event);
  if(!next) return false;
  state.phase = *next;
  state.value["status"] = spelling(*next);
  return true;
}
inline Reply output(State state, bool submit = false) { return {Code::ok, {}, state.value.dump(), submit}; }
inline Reply check_owner(OwnerCheck value) {
  if(!value.saved.present || !value.incoming.present || value.saved.endpoint != value.incoming.endpoint)
    return refused("This review belongs to a different endpoint.");
  if(value.saved.chat != value.incoming.chat || value.saved.thread != value.incoming.thread ||
     (value.saved.user_bound && value.saved.user != value.incoming.user))
    return refused("This review belongs to a different user or conversation.");
  return {};
}
inline Reply select_pending(PendingQuery query) {
  for(std::size_t i = 0; i < query.candidates.size(); ++i) {
    auto candidate = std::move(query.candidates[i]);
    if(!candidate.completed && check_owner({std::move(candidate.owner), query.incoming}).code == Code::ok) return {Code::ok, {}, std::to_string(i)};
  }
  return refused("No pending memory proposals.");
}
// Only the normalized human Task identity crosses the language boundary.
// Accepted-draft selection, scope and mutation identity are owned here.
inline Reply requests(std::string raw, std::string source_task) {
  auto state = decode(std::move(raw));
  if(!state) return malformed();
  auto const& source = state->value.at("source");
  auto task = source.find("task_id");
  if(task == source.end() || !proposal::truthy(*task)) {
    if(!source_task.empty()) return malformed();
  } else if(source_task.empty() || (task->is_string() && *task != source_task)) return malformed();
  if(auto kind = source.find("source_kind"); kind != source.end() && *kind == "bunshin" && source_task.empty())
    return refused("Bunshin proposal has no authoritative Task binding.");
  Json rows = Json::array();
  auto batch = state->value.at("batch_id").get<std::string>();
  for(auto const& draft : state->value.at("drafts")) {
    if(draft.at("decision") != "accepted") continue;
    auto const& content = draft.at("content");
    Json task_id = nullptr, canonical = nullptr;
    if(!source_task.empty()) task_id = source_task;
    else if(auto item = content.find("task_id"); item != content.end() && !item->is_null()) {
      if(!item->is_string()) return malformed();
      if(!item->get<std::string>().empty()) task_id = *item;
    }
    if(auto item = content.find("canonical_key"); item != content.end()) {
      if(!item->is_null() && !item->is_string()) return malformed();
      canonical = *item;
    }
    Json payload{
        {"memory_candidate_source", "approval"}, {"source", source}, {"source_excerpt", content.at("source_excerpt")}, {"user_edited", draft.at("edited")}};
    Json row{{"kind", content.at("kind")},
             {"mutation_id", batch + ":" + draft.at("candidate_id").get<std::string>()},
             {"title", content.at("title")},
             {"summary", content.at("summary")},
             {"search_text", content.at("search_text")},
             {"scope", task_id.is_null() ? "system" : "task"},
             {"task_id", std::move(task_id)},
             {"canonical_key", std::move(canonical)},
             {"dedupe_fingerprint", nullptr},
             {"topics", content.at("topics")}};
    auto star = content.find("star");
    if(star != content.end() && !star->is_null() && !(star->is_string() && *star == "")) {
      if(!star->is_object()) return malformed();
      for(auto it = star->begin(); it != star->end(); ++it)
        if(!std::ranges::any_of(proposal::star_fields, [&](auto key) { return it.key() == key; }) || !it->is_string()) return malformed();
    }
    for(auto key : proposal::star_fields) {
      Json field = "";
      if(star != content.end() && star->is_object()) {
        if(auto value = star->find(key); value != star->end()) {
          field = *value;
          payload[key] = field;
        }
      }
      row[std::string(key) + "_text"] = std::move(field);
    }
    row["payload"] = std::move(payload);
    rows.push_back(std::move(row));
  }
  return {Code::ok, {}, rows.dump()};
}
inline std::size_t line_break(std::string_view value) noexcept {
  if(value.empty()) return 0;
  auto c = static_cast<unsigned char>(value.front());
  if(c == '\r') return value.starts_with("\r\n") ? 2 : 1;
  if(c == '\n' || c == '\v' || c == '\f' || (c >= 0x1c && c <= 0x1e)) return 1;
  if(value.starts_with("\xc2\x85")) return 2;
  if(value.starts_with("\xe2\x80\xa8") || value.starts_with("\xe2\x80\xa9")) return 3;
  return 0;
}
inline Json topics(std::string value) {
  Json result = Json::array();
  std::set<std::string, std::less<>> seen;
  auto add = [&](std::string_view raw) {
    auto line = text::strip(std::string(raw));
    if(!line.empty() && seen.insert(line).second) result.push_back(std::move(line));
  };
  std::size_t start = 0, cursor = 0;
  std::string_view body = value;
  while(cursor < body.size()) {
    if(auto width = line_break(body.substr(cursor))) {
      add(body.substr(start, cursor - start));
      cursor += width;
      start = cursor;
    } else ++cursor;
  }
  add(body.substr(start));
  return result;
}
inline Reply create(std::string batch, std::string provider, std::string source_raw, std::string route_raw, std::string candidates_raw, bool legacy) {
  auto source = parsed(std::move(source_raw)), route = parsed(std::move(route_raw)), candidates = parsed(std::move(candidates_raw));
  if(!source || !route || !candidates || !source->is_object() || !route->is_object() || batch.empty() || provider.empty()) return malformed();
  auto normalized = proposal::normalize(std::move(*candidates), legacy ? std::nullopt : std::optional<std::size_t>(proposal::default_limit));
  Json diagnostics = std::move(normalized.diagnostics), drafts = Json::array();
  if(auto found = source->find("normalization_diagnostics"); found != source->end() && proposal::truthy(*found)) {
    // Preserve the existing JSON iterable behavior at the stored source
    // boundary. Strings iterate Unicode scalars, objects iterate keys.
    if(found->is_array()) {
      for(auto const& item : *found) diagnostics.push_back(item);
    } else if(found->is_object()) {
      for(auto it = found->begin(); it != found->end(); ++it) diagnostics.push_back(it.key());
    } else if(found->is_string()) {
      auto body = found->get<std::string>();
      for(std::size_t at = 0; at < body.size();) {
        auto first = static_cast<unsigned char>(body[at]);
        std::size_t width = first < 0x80 ? 1 : first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
        diagnostics.push_back(body.substr(at, width));
        at += width;
      }
    } else return refused("invalid memory proposal normalization diagnostics");
  }
  std::size_t index = 0;
  for(auto& item : normalized.candidates) {
    auto search = item.find("search_text");
    if(search == item.end() || !proposal::truthy(*search)) {
      auto excerpt = item.at("source_excerpt");
      item["search_text"] = std::move(excerpt);
    }
    if(!item.contains("topics")) item["topics"] = Json::array();
    drafts.push_back({{"candidate_id", "c" + std::to_string(++index)}, {"content", std::move(item)}, {"decision", "pending"}, {"edited", false}});
  }
  Json state{{"batch_id", std::move(batch)},
             {"revision", 1},
             {"status", drafts.empty() ? "completed" : "reviewing"},
             {"source", std::move(*source)},
             {"route", std::move(*route)},
             {"drafts", std::move(drafts)},
             {"diagnostics", std::move(diagnostics)},
             {"provider_id", std::move(provider)},
             {"authorization", ""},
             {"result", Json::object()},
             {"error", ""}};
  return {Code::ok, {}, state.dump()};
}
inline Reply resume(std::string raw, std::string route_raw) {
  auto state = decode(std::move(raw));
  auto route = parsed(std::move(route_raw));
  if(!state || !route || !route->is_object()) return malformed();
  if(!advance(*state)) return refused("Memory review revision exhausted.");
  state->value["route"] = std::move(*route);
  return output(std::move(*state));
}
inline bool submit_operation(std::string_view value) noexcept { return value == "submit" || value == "retry"; }
inline std::size_t count(State const& state, std::string_view decision) {
  return std::ranges::count_if(state.value.at("drafts"), [&](auto const& item) { return item.at("decision") == decision; });
}
inline Reply apply(std::string raw, Action action) {
  auto state = decode(std::move(raw));
  if(!state) return malformed();
  if(state->phase == S::Completed) return output(std::move(*state));
  if(action.revision != std::to_string(state->revision)) return refused("This review has changed; reopen the current batch.");
  if(submit_operation(action.operation)) {
    if(count(*state, "pending")) return refused("Mark every candidate before submitting the batch.");
    return output(std::move(*state), true);
  }
  if(action.operation == "accept" || action.operation == "skip" || action.operation == "save") {
    auto& drafts = state->value.at("drafts");
    auto draft = std::ranges::find_if(drafts, [&](auto const& item) { return item.at("candidate_id") == action.candidate; });
    if(draft == drafts.end()) return refused("Candidate not found.");
    if(action.operation == "save") {
      auto& content = draft->at("content");
      auto key = std::string_view(action.field);
      bool star = std::ranges::any_of(proposal::star_fields, [&](auto field) { return key == field; });
      if(key != "title" && key != "summary" && key != "search_text" && key != "topics" && !(star && content.at("kind") == "case"))
        return refused("This field cannot be edited.");
      if(!action.value || (key != "topics" && text::strip(*action.value).empty())) return refused("Enter the complete field value.");
      if(star) content.at("star")[action.field] = std::move(*action.value);
      else if(key == "topics") content[action.field] = topics(std::move(*action.value));
      else content[action.field] = std::move(*action.value);
      (*draft)["edited"] = true;
      (*draft)["decision"] = "pending";
    } else (*draft)["decision"] = action.operation == "accept" ? "accepted" : "skipped";
    if(!transition(*state, E::Edit)) return malformed();
    state->value["authorization"] = "";
  } else if(action.operation != "view" && action.operation != "edit" && action.operation != "field" && action.operation != "overview")
    return refused("Unknown review action.");
  if(!advance(*state)) return refused("Memory review revision exhausted.");
  return output(std::move(*state));
}
inline bool complete(State& state, E event, Json refs, std::optional<Json> provider, std::uint64_t increments = 1) {
  if(!transition(state, event) || !advance(state, increments)) return false;
  Json result{{"references", std::move(refs)}, {"accepted", count(state, "accepted")}, {"skipped", count(state, "skipped")}};
  if(provider && !provider->is_null()) result["provider_result"] = std::move(*provider);
  state.value["result"] = std::move(result);
  state.value["drafts"] = Json::array();
  state.value["authorization"] = "";
  state.value["error"] = "";
  return true;
}
inline bool digest_string(std::string_view value) noexcept {
  return value.size() == 64 && std::ranges::all_of(value, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
inline Reply submit(std::string raw, Action action, unsigned requests, std::string digest) {
  auto state = decode(std::move(raw));
  if(!state) return malformed();
  if(state->phase == S::Completed || !submit_operation(action.operation) || action.revision != std::to_string(state->revision))
    return refused("This review has changed; reopen the current batch.");
  if(count(*state, "pending")) return refused("Mark every candidate before submitting the batch.");
  if(requests != count(*state, "accepted") || (requests && !digest_string(digest))) return malformed();
  if(!requests) {
    if(!complete(*state, E::CompleteEmpty, Json::array(), {}, 2)) return refused("Memory review revision exhausted.");
  } else {
    if(!transition(*state, E::Authorize) || !advance(*state)) return refused("Memory review revision exhausted.");
    state->value["authorization"] = std::move(digest);
  }
  return output(std::move(*state));
}
inline Reply check_submission(std::string raw, std::string digest) {
  auto state = decode(std::move(raw));
  if(!state) return malformed();
  if(state->phase != S::Authorized || !digest_string(digest) || state->value.at("authorization") != digest)
    return refused("This batch has not received final submission authorization.");
  return {};
}
inline Reply should_reconcile(std::string raw) {
  auto state = decode(std::move(raw));
  if(!state) return malformed();
  return {Code::ok, {}, state->phase != S::Completed && state->value.at("authorization") != "" ? "true" : "false"};
}
inline Reply matches_provider(std::string raw, std::string provider, bool available) {
  auto state = decode(std::move(raw));
  if(!state) return malformed();
  return {Code::ok, {}, available && state->value.at("provider_id") == provider ? "true" : "false"};
}
inline Reply finish(std::string raw, std::string refs_raw, std::string provider_raw) {
  auto state = decode(std::move(raw));
  auto refs = parsed(std::move(refs_raw)), provider = parsed(std::move(provider_raw));
  if(!state || !refs || !strings(*refs) || !provider || !(provider->is_null() || provider->is_object()) ||
     !digest_string(state->value.at("authorization").get<std::string>()))
    return malformed();
  if(!complete(*state, E::CompleteReceipt, std::move(*refs), std::move(provider))) return malformed();
  return output(std::move(*state));
}
inline Reply reconcile(std::string raw, std::string digest, std::string receipt_digest, std::string refs) {
  if(!digest_string(digest) || digest != receipt_digest) return refused("The batch commit receipt does not match the draft.");
  // A receipt can settle an authorized or failed batch; never replay the provider.
  return finish(std::move(raw), std::move(refs), "null");
}
inline Reply fail(std::string raw, std::string diagnostic, std::string provider_raw) {
  auto state = decode(std::move(raw));
  auto provider = parsed(std::move(provider_raw));
  if(!state || !provider || !provider->is_object() || !digest_string(state->value.at("authorization").get<std::string>()) || !transition(*state, E::Fail) ||
     !advance(*state))
    return malformed();
  state->value["error"] = std::move(diagnostic);
  state->value.at("result")["provider_result"] = std::move(*provider);
  return output(std::move(*state));
}
}
