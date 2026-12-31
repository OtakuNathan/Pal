#pragma once
#include "checkpoint.hpp"
#include "../history/endpoint_bindings.hpp"
namespace pal::native_v1::bootstrap {
using history::EndpointHistoryReceipt;
using history::EndpointHistoryCode;
using history::observe_endpoint_snapshot;
inline EndpointHistoryReceipt observe_endpoint_history(persistence::Reply receipt) {
  namespace p = persistence;
  if(!receipt.failure.ok()) return {EndpointHistoryCode::journal, receipt.failure, receipt.sequence, {}};
  if(!receipt.sequence) return {};
  auto decoded = p::decode_value(std::exchange(receipt.snapshot, {}));
  if(!decoded.failure.ok()) return {EndpointHistoryCode::schema, decoded.failure, receipt.sequence, {}};
  return observe_endpoint_snapshot(transfer::move(decoded).value, receipt.sequence);
}
inline EndpointHistoryReceipt read_endpoint_history(std::string root) { return observe_endpoint_history(read_checkpoint(transfer::move(root))); }
}
