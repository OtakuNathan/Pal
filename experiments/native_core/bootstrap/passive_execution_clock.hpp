#pragma once
#include "../execution/logical_state.hpp"
#include "../persistence/journal.hpp"

namespace pal::native_v1::bootstrap::execution_clock {
// The independent ordinary-text host has no tool/permission owner. Adopt
// only the already supported semantic lifetime data, using the actual
// logical Store. Other checkpoint state must be retained by a different
// composition; it is never silently stripped or interpreted as authority.
namespace l = execution::logical;
namespace p = persistence;
enum class Code { invalid, requires_result_owner };
using Decode = std::variant<l::StateBundle, Code>;
inline bool exact(p::Json const& value, std::initializer_list<std::string_view> fields) {
  if(!value.is_object() || value.size() != fields.size()) return false;
  for(auto field : fields)
    if(!value.contains(std::string(field))) return false;
  return true;
}
inline bool identity(std::string_view value) {
  return !value.empty() && value.find('\0') == value.npos && value.find_first_not_of(" \t\r\n\v\f") != value.npos;
}
inline std::optional<l::Turn> count(p::Json const& value) {
  if(value.is_number_unsigned()) return value.get<l::Turn>();
  if(value.is_number_integer()) {
    auto n = value.get<std::int64_t>();
    if(n >= 0) return static_cast<l::Turn>(n);
  }
  return {};
}
inline Decode decode(p::Json value) {
  if(!exact(value, {"logical_execution", "turn_contexts", "result_snapshots"})) return Code::invalid;
  auto& logical = value["logical_execution"];
  auto& contexts = value["turn_contexts"];
  auto& results = value["result_snapshots"];
  if(!exact(logical, {"sessions"}) || !logical["sessions"].is_object() || !contexts.is_object() || !exact(results, {"refs"}) || !results["refs"].is_array())
    return Code::invalid;
  if(!results["refs"].empty()) return Code::requires_result_owner;
  l::StateBundle bundle;
  auto& sessions = logical["sessions"];
  bundle.sessions.reserve(sessions.size());
  for(auto i = sessions.begin(); i != sessions.end(); ++i) {
    auto& row = i.value();
    if(!identity(i.key()) || !exact(row, {"current_user_turn", "input_ids", "retention_user_turns", "snapshots", "file_results", "retired"}) ||
       !row["input_ids"].is_object() || !row["snapshots"].is_object() || !row["file_results"].is_object() || !row["retired"].is_boolean())
      return Code::invalid;
    if(!row["snapshots"].empty() || !row["file_results"].empty()) return Code::requires_result_owner;
    auto turn = count(row["current_user_turn"]), retention = count(row["retention_user_turns"]);
    if(!turn || !retention || !*retention) return Code::invalid;
    l::SessionData session;
    session.id = i.key();
    session.turn = *turn;
    session.retention = *retention;
    session.retired = row["retired"].get<bool>();
    auto& inputs = row["input_ids"];
    for(auto input = inputs.begin(); input != inputs.end(); ++input) {
      auto n = count(input.value());
      if(!identity(input.key()) || !n || !*n || *n > *turn) return Code::invalid;
      session.inputs.emplace(input.key(), *n);
    }
    bundle.sessions.push_back(std::move(session));
  }
  for(auto i = contexts.begin(); i != contexts.end(); ++i) {
    auto& row = i.value();
    if(!identity(i.key()) || !exact(row, {"execution_lifetime_id", "input_id", "current_user_turn", "retention_user_turns"}) ||
       !row["execution_lifetime_id"].is_string() || !row["input_id"].is_string())
      return Code::invalid;
    auto lifetime = row["execution_lifetime_id"].get<std::string>(), input = row["input_id"].get<std::string>();
    auto turn = count(row["current_user_turn"]), retention = count(row["retention_user_turns"]);
    if(!identity(lifetime) || !identity(input) || !turn || !retention || !*retention) return Code::invalid;
    bundle.contexts.emplace(i.key(), l::Context{std::move(lifetime), std::move(input), *turn, *retention});
  }
  return bundle;
}
inline p::Json encode(l::StateBundle bundle) {
  p::Json sessions = p::Json::object(), contexts = p::Json::object();
  for(auto& session : bundle.sessions) {
    sessions.emplace(std::move(session.id), p::Json{{"current_user_turn", session.turn},
                                                    {"input_ids", std::move(session.inputs)},
                                                    {"retention_user_turns", session.retention},
                                                    {"snapshots", p::Json::object()},
                                                    {"file_results", p::Json::object()},
                                                    {"retired", session.retired}});
  }
  for(auto& [id, context] : bundle.contexts)
    contexts.emplace(id, p::Json{{"execution_lifetime_id", std::move(context.session)},
                                 {"input_id", std::move(context.input)},
                                 {"current_user_turn", context.turn},
                                 {"retention_user_turns", context.retention}});
  return {
      {"logical_execution", {{"sessions", std::move(sessions)}}}, {"turn_contexts", std::move(contexts)}, {"result_snapshots", {{"refs", p::Json::array()}}}};
}
}
