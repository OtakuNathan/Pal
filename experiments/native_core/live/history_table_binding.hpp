#pragma once
#include "turn_table.hpp"
namespace portal::pal_live {
class HistoryTable {
  ::pal::native_v1::history::TurnTable table_;
  using TableNumber = ::pal::native_v1::history::TableNumber;
  using TurnInputs = ::pal::native_v1::history::TurnInputs;

public:
  explicit HistoryTable(TableNumber initial) : table_(initial) {}
  auto index() const { return table_.index(); }
  auto lookup(std::string const& id) const { return table_.lookup(id); }
  auto read(std::string const& id, TableNumber token) const { return table_.read(id, token); }
  auto open_round(std::string const& id) const { return table_.open_round(id); }
  auto read_base(std::string const& id, TableNumber token) const { return table_.read_base(id, token); }
  auto read_round(std::string const& id, TableNumber token) const { return table_.read_round(id, token); }
  auto stream_assistant(std::string const& id, std::string const& payload) { return table_.stream_assistant(id, payload); }
  auto prepare(int kind, TurnInputs inputs) { return table_.prepare(static_cast<::pal::native_v1::history::TableChange>(kind), std::move(inputs)); }
  auto publish(TableNumber ticket) noexcept { return table_.publish(ticket); }
  auto abort(TableNumber ticket) noexcept { return table_.abort(ticket); }
};
}
