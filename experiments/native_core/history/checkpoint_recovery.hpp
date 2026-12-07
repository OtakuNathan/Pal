#pragma once
#include "turn_table.hpp"
#include "../persistence/values.hpp"

namespace pal::native_v1::history {
// Native cold recovery codec. The caller owns the private table and decides
// when its prepared ticket may publish. This synchronous borrow cannot
// escape; neither the persistence bytes nor the result retain the table.
inline TableColdSnapshotPrepared prepare_packed_checkpoint(TurnTable& table, persistence::Bytes bytes, std::string repair_root) {
  auto decoded = persistence::decode_value<ir::Json>(std::move(bytes));
  if(!decoded.failure.ok()) return {{{TableCode::syntax, "invalid packed cold history"}}, {}};
  return table.prepare_cold_snapshot_value(std::move(decoded.value), std::move(repair_root));
}
inline TableColdSnapshotPrepared prepare_detached_checkpoint_value(TurnTable& table, ir::Json records, std::string repair_root, ir::Json root) {
  auto payload = ir::Json::array();
  payload.push_back(std::move(records));
  payload.push_back(std::move(root));
  return table.prepare_cold_snapshot_value(std::move(payload), std::move(repair_root));
}
inline TableColdSnapshotPrepared prepare_detached_checkpoint(TurnTable& table, persistence::Bytes records, std::string repair_root, ir::Json root) {
  auto value = persistence::decode_value<ir::Json>(std::move(records));
  if(!value.failure.ok()) return {{{TableCode::syntax, "invalid packed recovery records"}}, {}};
  return prepare_detached_checkpoint_value(table, std::move(value.value), std::move(repair_root), std::move(root));
}
inline TableColdSnapshotPrepared prepare_detached_checkpoint_text(TurnTable& table, persistence::Bytes records, std::string repair_root,
                                                                  std::string root_payload) {
  // Retain the established failure precedence: records before root.
  auto value = persistence::decode_value<ir::Json>(std::move(records));
  if(!value.failure.ok()) return {{{TableCode::syntax, "invalid packed recovery records"}}, {}};
  auto root = ir::parse_json(root_payload);
  if(auto* error = std::get_if<ir::Error>(&root)) return {{table_error(*error)}, {}};
  return prepare_detached_checkpoint_value(table, std::move(value.value), std::move(repair_root), std::get<ir::Json>(std::move(root)));
}
inline TableRead read_packed_recovery_references(persistence::Bytes bytes) {
  auto decoded = persistence::decode_value<ir::Json>(std::move(bytes));
  if(!decoded.failure.ok()) return {{TableCode::syntax, "invalid packed recovery history"}, {}};
  auto facts = cold_record::recovery_reference_facts(std::move(decoded.value));
  if(auto* error = std::get_if<TableOutcome>(&facts)) return {*error, {}};
  return {{}, std::get<ir::Json>(std::move(facts)).dump()};
}
}
