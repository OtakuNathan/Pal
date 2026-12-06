#include "pal_native/archive_plan.hpp"
#include <algorithm>
#include <set>
#include <string_view>
#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive classification must compile without exceptions
#endif

namespace pal::native_v1::persistence::archive {
Receipt plan(Query query) noexcept {
  // Local views borrow only the owning Query for this synchronous call;
  // nothing is retained in the detached receipt.
  using KeyView = std::pair<std::string_view, std::string_view>;
  std::set<KeyView> live, covered;
  for(auto const& key : query.live) live.emplace(key.first, key.second);
  std::set<std::string_view> compact(query.compact_ids.begin(), query.compact_ids.end());
  Receipt receipt;
  receipt.decisions.reserve(query.batches.size());
  std::vector<std::size_t> prepared;
  prepared.reserve(query.batches.size());
  for(std::size_t i = 0; i != query.batches.size(); ++i) {
    auto const& batch = query.batches[i];
    if((batch.kind != Kind::compact && batch.kind != Kind::reset) || (batch.state != State::prepared && batch.state != State::committed))
      return {Code::invalid, {}};
    bool committed = batch.state == State::committed ||
                     (batch.kind == Kind::compact && batch.source == query.incarnation && compact.contains(batch.operation_id)) ||
                     (batch.kind == Kind::reset && batch.target && *batch.target == query.incarnation);
    if(!committed) {
      prepared.push_back(i);
      continue;
    }
    bool overlap = false;
    for(auto const& id : batch.message_ids) {
      KeyView key{batch.source, id};
      overlap |= live.contains(key);
      covered.insert(std::move(key));
    }
    receipt.decisions.push_back({i, overlap ? Disposition::overlap : Disposition::publish});
  }
  // Preserve stable committed-first order and the original full committed
  // coverage set. Effects still consume the decisions in that order.
  for(auto i : prepared) {
    auto const& batch = query.batches[i];
    bool source_live = batch.source == query.incarnation &&
                       std::all_of(batch.message_ids.begin(), batch.message_ids.end(), [&](auto const& id) { return live.contains({batch.source, id}); });
    bool batch_covered = std::all_of(batch.message_ids.begin(), batch.message_ids.end(), [&](auto const& id) { return covered.contains({batch.source, id}); });
    receipt.decisions.push_back({i, source_live || batch_covered ? Disposition::retire_covered : Disposition::verify_published});
  }
  return receipt;
}
}
