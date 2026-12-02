#pragma once
#include "turn_table.hpp"
#include "../execution/owner_cell.hpp"
namespace portal::pal_live {
inline ::pal::native_v1::history::TableRead read_selected_turn(::pal::native_v1::history::TableSelectionPin pin) {
  if(pin.owner != std::this_thread::get_id()) return {{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}, {}};
  if(!pin.value) return {{::pal::native_v1::history::TableCode::invalid, "empty selected turn pin"}, {}};
  return ::pal::native_v1::history::encode_turn(*pin.value);
}
inline ::pal::native_v1::history::TableRead read_selected_message(::pal::native_v1::history::TableSelectionPin pin,
                                                                  ::pal::native_v1::history::TableNumber position) {
  using namespace ::pal::native_v1::history;
  if(pin.owner != std::this_thread::get_id()) return {{TableCode::wrong_owner, "foreign turn owner"}, {}};
  if(!pin.value || position.value >= pin.value->messages->size()) return {{TableCode::invalid, "invalid selected message position"}, {}};
  auto encoded = ::pal::native_v1::ir::encode_message((*pin.value->messages)[position.value]);
  if(auto* e = std::get_if<::pal::native_v1::ir::Error>(&encoded)) return {table_error(*e), {}};
  return {{}, std::get<::pal::native_v1::ir::Json>(encoded).dump()};
}
class HistoryTable {
  using Table = ::pal::native_v1::history::TurnTable;
  using TableNumber = ::pal::native_v1::history::TableNumber;
  using TurnInputs = ::pal::native_v1::history::TurnInputs;
  using Outcome = ::pal::native_v1::history::TableOutcome;
  ::pal::native_v1::execution::OwnerCell<Table> table_;
  const std::thread::id owner_ = std::this_thread::get_id();

  template <class F> auto read_owner(F fn) const {
    using R = std::invoke_result_t<F, Table const&>;
    if(owner_ != std::this_thread::get_id()) return R{Outcome{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}};
    return table_.read(std::move(fn));
  }
  template <class F> auto write_owner(F fn) {
    using R = std::invoke_result_t<F, Table&>;
    if(owner_ != std::this_thread::get_id()) {
      if constexpr(std::is_same_v<R, Outcome>) return Outcome{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"};
      else return R{Outcome{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}};
    }
    return table_.write(std::move(fn));
  }

public:
  explicit HistoryTable(TableNumber initial) : table_(initial) {}
  auto checkpoint(::pal::native_v1::history::CheckpointCursor prior) {
    return write_owner([prior = std::move(prior)](Table& table) mutable { return table.checkpoint(std::move(prior)); });
  }
  auto index() const {
    return read_owner([](Table const& table) { return table.index(); });
  }
  auto view_context(std::string const& id, TableNumber token, bool settled) const {
    return read_owner([&id, token, settled](Table const& table) { return table.view_context(id, token, settled); });
  }
  auto round_safety(std::string const& id) const {
    return read_owner([&id](Table const& table) { return table.round_safety(id); });
  }
  auto frozen_preamble(std::string const& epoch, TableNumber known) const {
    return read_owner([&epoch, known](Table const& table) { return table.frozen_preamble(epoch, known); });
  }
  auto has_successful_tool(std::string const& alias) const {
    return read_owner([&alias](Table const& table) { return table.has_successful_tool(alias); });
  }
  auto lookup(std::string const& id) const {
    return read_owner([&id](Table const& table) { return table.lookup(id); });
  }
  auto project_settled(std::string const& id, TableNumber token) {
    using Result = ::pal::native_v1::history::TableProjectionBatch;
    if(owner_ != std::this_thread::get_id()) return Result{{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}};
    auto cached = table_.read([&id, token](Table const& table) { return table.cached_projection(id, token); });
    if(cached) return std::move(*cached);
    return write_owner([&id, token](Table& table) { return table.project_settled(id, token); });
  }
  ::pal::native_v1::history::TableProjectionWithFacts project_settled_with_facts(std::string const& id, TableNumber token) {
    return {project_settled(id, token)};
  }
  auto select_history(std::string const& input, TableNumber known) {
    using Result = ::pal::native_v1::history::TableSelection;
    if(owner_ != std::this_thread::get_id()) return Result{{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}};
    auto cached = table_.read([&input, known](Table const& table) { return table.cached_selection(input, known); });
    if(cached) return std::move(*cached);
    return write_owner([&input](Table& table) { return table.select_history(input); });
  }
  auto read(std::string const& id, TableNumber token) {
    return write_owner([&id, token](Table& table) { return table.read(id, token); });
  }
  auto open_round(std::string const& id) const {
    return read_owner([&id](Table const& table) { return table.open_round(id); });
  }
  auto read_base(std::string const& id, TableNumber token) const {
    return read_owner([&id, token](Table const& table) { return table.read_base(id, token); });
  }
  auto read_round(std::string const& id, TableNumber token) const {
    return read_owner([&id, token](Table const& table) { return table.read_round(id, token); });
  }
  auto stream_assistant(std::string const& id, std::string const& payload) {
    return write_owner([&id, &payload](Table& table) { return table.stream_assistant(id, payload); });
  }
  auto prepare(int kind, TurnInputs inputs) {
    return write_owner([kind, inputs = std::move(inputs)](Table& table) mutable {
      return table.prepare(static_cast<::pal::native_v1::history::TableChange>(kind), std::move(inputs));
    });
  }
  auto publish(TableNumber ticket) noexcept {
    return write_owner([ticket](Table& table) { return table.publish(ticket); });
  }
  auto abort(TableNumber ticket) noexcept {
    return write_owner([ticket](Table& table) { return table.abort(ticket); });
  }
};
}
