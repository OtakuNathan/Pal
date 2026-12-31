#ifdef PAL_NATIVE_DIALOGUE
#include "../endpoint_usage.hpp"
#include "../../config/plugin_storage.hpp"
#include "../../include/pal_native/drain.hpp"
#include "pal_native/storage/owner.hpp"
#include "endpoint_role_lease.hpp"
#include "endpoint_role_history.hpp"

namespace pal::native_v1::plugins::offline {
EndpointUsage::EndpointUsage(std::filesystem::path root) : root_(transfer::move(root)) {}
EndpointUsage::~EndpointUsage() = default;
EndpointUsage::EndpointUsage(EndpointUsage&&) noexcept = default;
std::optional<EndpointUsage> EndpointUsage::open(std::filesystem::path directory) {
  auto root = config::plugin_storage_root(transfer::move(directory), "bunshin");
  if(!root) return {};
  return EndpointUsage(*transfer::move(root));
}
int EndpointUsage::close() noexcept {
  auto held = std::exchange(lease_, {});
  return held ? held->close() : 0;
}
std::optional<RoleLeaseFailure> EndpointUsage::fence() {
  if(lease_) return {};
  // An empty observation alone cannot authorize a mutation. Recheck
  // absence under the same lock used by the manager and archive cutover.
  auto acquired = RoleLifecycleLease::acquire(root_, RoleLeaseUse::absence);
  if(auto* fault = std::get_if<RoleLeaseFailure>(&acquired)) return *fault;
  auto held = storage::try_owner<RoleLifecycleLease>(std::get<RoleLifecycleLease>(transfer::move(acquired)));
  if(!held) return RoleLeaseFailure{RoleLeaseCode::lock, ENOMEM};
  lease_.reset(held.release());
  return {};
}
UsageEvidence EndpointUsage::inspect(std::vector<std::string> affected) {
  namespace fs = std::filesystem;
  auto absent = [](fs::file_status status, std::error_code error) {
    return status.type() == fs::file_type::not_found && (!error || error == std::errc::no_such_file_or_directory);
  };
  auto refused = [](RoleHistoryFailure failure) { return UsageEvidence{{}, failure, RoleQuiescence::unverified}; };
  std::error_code ec;
  if(lease_) return refused({RoleHistoryCode::database, EBUSY});
  auto marker = fs::symlink_status(root_ / "data/.bunshin-archive-cutover.json", ec);
  if(!absent(marker, ec)) return refused({RoleHistoryCode::quiescence, ec.value()});
  auto status = fs::symlink_status(root_ / "data/bunshin", ec);
  if(absent(status, ec)) return {};
  if(ec || !fs::is_directory(status)) return refused({RoleHistoryCode::database, ec.value()});
  auto acquired = RoleLifecycleLease::acquire(root_, RoleLeaseUse::observation);
  if(auto* failure = std::get_if<RoleLeaseFailure>(&acquired)) return refused({RoleHistoryCode::database, failure->system});
  auto held = storage::try_owner<RoleLifecycleLease>(std::get<RoleLifecycleLease>(transfer::move(acquired)));
  if(!held) return refused({RoleHistoryCode::database, ENOMEM});
  lease_.reset(held.release());
  auto publication = observe_role_publications(root_);
  if(publication != RoleQuiescence::stopped) return {{}, RoleHistoryFailure{RoleHistoryCode::quiescence}, publication};
  auto observed = inspect_role_history(root_);
  if(auto* failure = std::get_if<RoleHistoryFailure>(&observed)) return refused(*failure);
  auto receipt = std::get<RoleHistoryReceipt>(transfer::move(observed));
  UsageEvidence result{{}, {}, RoleQuiescence::stopped, true};
  for(auto id : transfer::Drain{transfer::move(affected)})
    if(receipt.bindings.contains(id)) result.conflicts.push_back(transfer::move(id));
  for(auto group : transfer::Drain{transfer::move(receipt).groups}) {
    auto state = observe_role_group(transfer::move(group));
    if(state == RoleQuiescence::stopped) continue;
    result.quiescence.emplace(state);
    result.failure.emplace(RoleHistoryFailure{RoleHistoryCode::quiescence, static_cast<int>(state)});
    if(state == RoleQuiescence::live) break;
  }
  return result;
}
}
#endif
