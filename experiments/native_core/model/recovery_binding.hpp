#pragma once
#include "pal_native/model_registry.hpp"
#include "recovery_request.hpp"

namespace pal::native_v1::model {
// Identity is a lifetime seal, not an address supplied by the facade.
// One model host may never submit another host's retained generation pin.
struct RecoveryOwner final {};
using RecoveryOwnerPin = std::shared_ptr<RecoveryOwner const>;

// Minted on the FF owner when a physical stream returns LENGTH. The
// generation is retained independently of the retired registry's active
// endpoint index, as are the exact initial request and semantic response.
class RecoveryBinding final {
  RecoveryOwnerPin owner_;
  BoundService service_;
  std::string endpoint_;
  Generate origin_;
  ir::ResponseRef root_;
  mutable ir::RequestRef current_;
  // Only the originating FF lane marks or reads this payload guard. The
  // interpreter may compare the immutable root but never read join state.
  mutable bool physically_joined_ = false, transforming_ = false;
  mutable std::uint64_t active_ticket_ = 0, latest_ticket_ = 0;
  mutable std::vector<ir::ResponseRef> recognized_;

  bool recognizes(ir::ResponseRef value) const noexcept {
    return value && (value == root_ || std::find(recognized_.begin(), recognized_.end(), value) != recognized_.end());
  }

public:
  RecoveryBinding(RecoveryOwnerPin owner, BoundService service, std::string endpoint, Generate origin, ir::ResponseRef root)
      : owner_(std::move(owner)), service_(std::move(service)), endpoint_(std::move(endpoint)), origin_(std::move(origin)), root_(std::move(root)),
        current_(origin_.request) {}
  bool belongs(RecoveryOwnerPin owner, std::string_view endpoint) const noexcept {
    return owner_ == owner && endpoint_ == endpoint && bool(service_) && bool(root_) && physically_joined_;
  }
  void joined() const noexcept { physically_joined_ = true; }
  bool can_start(std::uint64_t ticket, ir::ResponseRef previous) const noexcept {
    return physically_joined_ && !active_ticket_ && !transforming_ && ticket > latest_ticket_ && recognizes(std::move(previous));
  }
  bool begin(std::uint64_t ticket, ir::ResponseRef previous, ir::RequestRef request) const noexcept {
    if(!request || !can_start(ticket, std::move(previous))) return false;
    active_ticket_ = latest_ticket_ = ticket;
    current_ = std::move(request);
    return true;
  }
  ir::Result<recovery::Candidate> candidate(std::uint64_t ticket, std::uint64_t attempt, std::uint64_t upper, ir::ResponseRef previous) const {
    if(!can_start(ticket, previous)) return ir::Error{ir::ErrorKind::schema, "native recovery candidate authority refused"};
    return recovery::compile_candidate(current_, std::move(previous), attempt != 0, upper, attempt);
  }
  bool accept(std::uint64_t ticket, ir::ResponseRef value) const {
    if(!value || !active_ticket_ || ticket != active_ticket_) return false;
    if(!recognizes(value)) recognized_.push_back(std::move(value));
    return true;
  }
  bool finish(std::uint64_t ticket) const noexcept {
    if(!active_ticket_ || ticket != active_ticket_) return false;
    active_ticket_ = 0;
    return true;
  }
  bool begin_transform(lease::access::shared_access<RecoveryTransform const> access) const noexcept {
    if(!physically_joined_ || active_ticket_ || transforming_) return false;
    auto admitted = access.read([this](RecoveryTransform const& command) {
      auto accepted = [this](auto const& fragment) { return recognizes(fragment.response); };
      return !command.retained.empty() && std::all_of(command.retained.begin(), command.retained.end(), accepted) &&
             std::all_of(command.discarded.begin(), command.discarded.end(), accepted);
    });
    transforming_ = admitted;
    return admitted;
  }
  bool finish_transform(ir::ResponseRef value) const {
    if(!transforming_ || active_ticket_ || !physically_joined_) return false;
    transforming_ = false;
    if(value && !recognizes(value)) recognized_.push_back(std::move(value));
    return true;
  }
  bool root_matches(ir::ResponseRef value) const noexcept { return bool(root_) && root_ == value; }
  BoundService service() const noexcept { return service_; }
  ir::RequestRef origin() const noexcept { return origin_.request; }
  std::string_view endpoint() const noexcept { return endpoint_; }
};
}
