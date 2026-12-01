#pragma once
#include "pal_native/prompt_ir.hpp"
#include <limits>
#include <list>
#include <map>
#include <set>
#include <thread>
#define SM_DEF "turn_publication.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::history {
enum class TurnState { active, settled, interrupted, aborted };
enum class TableChange : int { append = 1, replace = 2, replace_all = 3 };
enum class TableCode : int {
  ok = 0,
  missing = 1,
  duplicate = 2,
  stale = 3,
  invalid = 4,
  wrong_owner = 5,
  exhausted = 6,
  wrong_ticket = 7,
  syntax = 8,
  limit = 9,
  schema = 10
};
struct TableOutcome {
  TableCode code = TableCode::ok;
  std::string_view diagnostic;
  explicit operator bool() const noexcept { return code == TableCode::ok; }
};
struct TableNumber {
  std::uint64_t value = 0;
};
struct TurnKey {
  std::string id;
  std::uint64_t token;
};
struct TableIndex {
  TableOutcome outcome;
  std::vector<TurnKey> keys;
};
struct TableLookup {
  TableOutcome outcome;
  TableNumber token;
};
struct TableRead {
  TableOutcome outcome;
  std::string payload;
};
struct TablePrepared {
  TableOutcome outcome;
  TableNumber ticket;
  std::vector<std::uint64_t> tokens;
};
struct TurnInputs {
  std::vector<std::string> payloads;
};
struct Turn {
  std::string id;
  TurnState state;
  std::uint64_t revision;
  ir::Json metadata;
  ir::MessageBatch messages;
};
struct TurnTxn final : jacquard::TurnPublication::Machine<TurnTxn> {
  struct Rules {
    template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, TurnTxn&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(TurnTxn::validate_rulebook());

[[nodiscard]] inline TableOutcome table_error(ir::Error e) noexcept {
  switch(e.kind) {
  case ir::ErrorKind::syntax:
    return {TableCode::syntax, e.diagnostic};
  case ir::ErrorKind::limit:
    return {TableCode::limit, e.diagnostic};
  case ir::ErrorKind::schema:
    return {TableCode::schema, e.diagnostic};
  }
  return {TableCode::invalid, "unknown IR error"};
}
using TurnResult = std::variant<Turn, TableOutcome>;
[[nodiscard]] inline TurnResult decode_turn(std::string_view payload) {
  auto parsed = ir::parse_json(payload);
  if(auto* e = std::get_if<ir::Error>(&parsed)) return table_error(*e);
  auto v = std::move(std::get<ir::Json>(parsed));
  if(!v.is_object() || v.size() != 5 || !v.contains("turn_id") || !v.contains("state") || !v.contains("revision") || !v.contains("metadata") ||
     !v.contains("messages"))
    return TableOutcome{TableCode::schema, "invalid turn fields"};
  if(!v["turn_id"].is_string() || !v["state"].is_string() || !v["revision"].is_number_unsigned() || !v["metadata"].is_object())
    return TableOutcome{TableCode::schema, "invalid turn header"};
  auto id = std::move(v["turn_id"].get_ref<std::string&>());
  if(id.find_first_not_of(" \t\r\n\v\f") == id.npos || id.find('\0') != id.npos) return TableOutcome{TableCode::schema, "invalid turn identity"};
  auto const& state = v["state"].get_ref<std::string const&>();
  TurnState phase;
  if(state == "active") phase = TurnState::active;
  else if(state == "settled") phase = TurnState::settled;
  else if(state == "interrupted") phase = TurnState::interrupted;
  else if(state == "aborted") phase = TurnState::aborted;
  else return TableOutcome{TableCode::schema, "unknown turn state"};
  auto messages = ir::decode_messages(std::move(v["messages"]));
  if(auto* e = std::get_if<ir::Error>(&messages)) return table_error(*e);
  auto batch = std::move(std::get<ir::MessageBatch>(messages));
  std::set<std::string_view> calls, results;
  for(auto const& message : *batch) {
    if(phase != TurnState::active && message.state == ir::State::in_progress) return TableOutcome{TableCode::schema, "closed turn has in-progress message"};
    for(auto const& part : message.parts) {
      if(auto* call = std::get_if<ir::ToolCall>(&part); call && !calls.insert(call->call_id).second)
        return TableOutcome{TableCode::schema, "duplicate tool call"};
      if(auto* result = std::get_if<ir::ToolResult>(&part); result && !results.insert(result->call_id).second)
        return TableOutcome{TableCode::schema, "duplicate tool result"};
    }
  }
  for(auto id : results)
    if(!calls.contains(id)) return TableOutcome{TableCode::schema, "orphan tool result"};
  if(phase != TurnState::active && calls.size() != results.size()) return TableOutcome{TableCode::schema, "closed turn has pending calls"};
  return Turn{std::move(id), phase, v["revision"].get<std::uint64_t>(), std::move(v["metadata"]), std::move(batch)};
}
[[nodiscard]] inline TableRead encode_turn(Turn const& turn) {
  auto messages = ir::encode_messages(turn.messages);
  if(auto* e = std::get_if<ir::Error>(&messages)) return {table_error(*e), {}};
  std::string_view state;
  switch(turn.state) {
  case TurnState::active:
    state = "active";
    break;
  case TurnState::settled:
    state = "settled";
    break;
  case TurnState::interrupted:
    state = "interrupted";
    break;
  case TurnState::aborted:
    state = "aborted";
    break;
  }
  ir::Json value = {
      {"turn_id", turn.id}, {"state", state}, {"revision", turn.revision}, {"metadata", turn.metadata}, {"messages", std::move(std::get<ir::Json>(messages))}};
  return {{}, value.dump()};
}

// The list owns record values; the index contains only owner-local iterators.
// Each prepared candidate owns its detached list/map nodes. Publishing does
// not allocate or invoke callbacks. A reentrant writer advances the epoch,
// making all older candidates stale without rejecting the legitimate writer.
class TurnTable final {
  struct Record {
    std::uint64_t token;
    Turn turn;
  };
  struct Data {
    std::list<Record> records;
    std::map<std::string, std::list<Record>::iterator, std::less<>> index;
  };
  struct Candidate {
    TableChange kind;
    std::uint64_t epoch;
    Data data;
    TurnTxn txn;
  };
  const std::thread::id owner_ = std::this_thread::get_id();
  Data current_;
  std::map<std::uint64_t, Candidate> pending_;
  std::uint64_t epoch_ = 0, next_ticket_ = 1, next_token_ = 1;
  bool on_owner() const noexcept { return owner_ == std::this_thread::get_id(); }

public:
  explicit TurnTable(TableNumber initial = {}) noexcept : epoch_(initial.value) {}
  TurnTable(TurnTable const&) = delete;
  TurnTable& operator=(TurnTable const&) = delete;
  [[nodiscard]] TableIndex index() const {
    if(!on_owner()) return {{TableCode::wrong_owner, "foreign turn owner"}, {}};
    TableIndex result;
    result.keys.reserve(current_.records.size());
    for(auto const& r : current_.records) result.keys.push_back({r.turn.id, r.token});
    return result;
  }
  [[nodiscard]] TableLookup lookup(std::string const& id) const noexcept {
    if(!on_owner()) return {{TableCode::wrong_owner, "foreign turn owner"}, {}};
    auto pos = current_.index.find(id);
    if(pos == current_.index.end()) return {{TableCode::missing, "unknown turn"}, {}};
    return {{}, {pos->second->token}};
  }
  // Native consumers pin the immutable message batch directly. No JSON or
  // Python object is required, and replacing the table record cannot revoke
  // an already acquired immutable batch.
  [[nodiscard]] std::variant<ir::MessageBatch, TableOutcome> read_messages(std::string const& id, TableNumber token) const {
    auto key = lookup(id);
    if(!key.outcome) return key.outcome;
    if(key.token.value != token.value) return TableOutcome{TableCode::stale, "turn record changed"};
    return current_.index.find(id)->second->turn.messages;
  }
  [[nodiscard]] TableRead read(std::string const& id, TableNumber token) const {
    if(!on_owner()) return {{TableCode::wrong_owner, "foreign turn owner"}, {}};
    auto pos = current_.index.find(id);
    if(pos == current_.index.end()) return {{TableCode::missing, "unknown turn"}, {}};
    if(pos->second->token != token.value) return {{TableCode::stale, "turn record changed"}, {}};
    return encode_turn(pos->second->turn);
  }
  [[nodiscard]] TablePrepared prepare(TableChange kind, TurnInputs inputs) {
    if(!on_owner()) return {{TableCode::wrong_owner, "foreign turn owner"}, {}, {}};
    if(kind != TableChange::append && kind != TableChange::replace && kind != TableChange::replace_all)
      return {{TableCode::invalid, "unknown turn change"}, {}, {}};
    if(kind != TableChange::replace_all && inputs.payloads.size() != 1) return {{TableCode::invalid, "single turn change requires one record"}, {}, {}};
    const auto max = std::numeric_limits<std::uint64_t>::max();
    if(!next_ticket_ || !next_token_ || epoch_ == max || inputs.payloads.size() - std::size_t(!inputs.payloads.empty()) > max - next_token_)
      return {{TableCode::exhausted, "turn identity exhausted"}, {}, {}};
    Data data;
    std::vector<std::uint64_t> tokens;
    tokens.reserve(inputs.payloads.size());
    for(auto const& input : inputs.payloads) {
      auto decoded = decode_turn(input);
      if(auto* error = std::get_if<TableOutcome>(&decoded)) return {*error, {}, {}};
      auto turn = std::move(std::get<Turn>(decoded));
      if(data.index.contains(turn.id) || (kind == TableChange::append && current_.index.contains(turn.id)))
        return {{TableCode::duplicate, "duplicate turn identity"}, {}, {}};
      if(kind == TableChange::replace && !current_.index.contains(turn.id)) return {{TableCode::missing, "unknown replacement turn"}, {}, {}};
      auto token = next_token_ + tokens.size();
      data.records.push_back({token, std::move(turn)});
      auto node = std::prev(data.records.end());
      data.index.emplace(node->turn.id, node);
      tokens.push_back(token);
    }
    auto ticket = next_ticket_++;
    next_token_ += tokens.size();
    pending_.try_emplace(ticket, Candidate{kind, epoch_, std::move(data), {}});
    return {{}, {ticket}, std::move(tokens)};
  }
  [[nodiscard]] TableOutcome publish(TableNumber ticket) noexcept {
    if(!on_owner()) return {TableCode::wrong_owner, "foreign turn owner"};
    auto pos = pending_.find(ticket.value);
    if(pos == pending_.end()) return {TableCode::wrong_ticket, "unknown turn candidate"};
    auto& p = pos->second;
    if(p.epoch != epoch_) return {TableCode::stale, "turn table changed during preparation"};
    if(!p.txn.dispatch<TurnTxn::Event::Publish>()) return {TableCode::invalid, "illegal turn publication"};
    if(p.kind == TableChange::append) {
      current_.records.splice(current_.records.end(), p.data.records);
      current_.index.merge(p.data.index);
    } else if(p.kind == TableChange::replace) {
      auto& record = p.data.records.front();
      *current_.index.find(record.turn.id)->second = std::move(record);
    } else {
      current_.records.swap(p.data.records);
      current_.index.swap(p.data.index);
    }
    ++epoch_;
    pending_.erase(pos);
    return {};
  }
  [[nodiscard]] TableOutcome abort(TableNumber ticket) noexcept {
    if(!on_owner()) return {TableCode::wrong_owner, "foreign turn owner"};
    auto pos = pending_.find(ticket.value);
    if(pos == pending_.end()) return {TableCode::wrong_ticket, "unknown turn candidate"};
    if(!pos->second.txn.dispatch<TurnTxn::Event::Discard>()) return {TableCode::invalid, "illegal turn discard"};
    pending_.erase(pos);
    return {};
  }
};
} // namespace pal::native_v1::history
