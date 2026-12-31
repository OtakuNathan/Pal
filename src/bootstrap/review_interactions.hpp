#pragma once
#include "local_resident_text.hpp"
#include "pal_native/drain.hpp"
#include <algorithm>

namespace pal::native_v1::bootstrap::review {
inline ReviewRequest stage(TaskProposal proposal) { return {proposal.batch, {}, true, transfer::move(proposal)}; }
inline ReviewRequest stage(CompactProposalDraft draft, bool interactive) { return {draft.batch, {}, interactive, transfer::move(draft)}; }

// The review owner emits either an actionable card or a terminal text
// for a completed/rejected batch. Never turn a malformed reply into an ACK.
struct Presentation {
  TaskContent content;
  std::optional<ReviewBinding> binding;
};
inline std::optional<Presentation> present(ReviewResponse result) {
  if(!result.ok || !result.binding || result.binding->batch.empty() || result.frames.size() != 2 ||
     !std::holds_alternative<channel::Completed>(result.frames.back()))
    return {};
  auto* frame = &result.frames.front();
  if(auto* card = std::get_if<channel::InteractiveCard>(frame); card && card->mode == channel::InteractionMode::open)
    return Presentation{TaskCard{TaskCardMode::memory, std::exchange(card->projection, {})}, std::exchange(result.binding, {})};
  if(auto* text = std::get_if<channel::TextDelta>(frame); text && result.binding->actions.empty()) return Presentation{std::exchange(text->text, {}), {}};
  return {};
}
inline std::optional<ReviewBinding> attach(ReviewResponse response, lease::access::exclusive_access<CacheHotResult> result) {
  auto staged = present(transfer::move(response));
  if(staged && staged->binding) {
    result->proposal.emplace(std::exchange(std::get<TaskCard>(staged->content).projection, {}));
    return std::exchange(staged->binding, {});
  }
  result->proposal_unconfirmed = true;
  return {};
}
inline ReviewResponse warning(std::string text) { return {{channel::TextDelta{"\n\nMemory proposal publication unconfirmed: " + transfer::move(text)}}, {}}; }
struct ProposedFrames {
  channel::HumanFrames frames;
  std::vector<ReviewBinding> bindings{};
  void append(std::vector<ReviewResponse> proposals) {
    if(proposals.empty() || frames.empty()) return;
    auto terminal = std::exchange(frames.back(), {});
    frames.pop_back();
    for(auto response : transfer::Drain{transfer::move(proposals)}) {
      if(response.binding) bindings.push_back(std::exchange(response.binding, {}).value());
      for(auto frame : transfer::Drain{transfer::move(response).frames}) {
        if(std::holds_alternative<channel::Completed>(frame)) continue;
        if(std::holds_alternative<channel::PresentationFailure>(frame))
          frames.emplace_back(
              channel::TextDelta{"\n\nMemory proposal publication unconfirmed: " + std::get<channel::PresentationFailure>(transfer::move(frame)).diagnostic});
        else frames.push_back(transfer::move(frame));
      }
    }
    frames.push_back(transfer::move(terminal));
  }
};

class Interactions final {
  static constexpr std::size_t review_binding_limit = 64;
  // Only published cards can authorize an exact selection. Scope is
  // allocated by the physical owner, not supplied by the peer.
  struct BoundReview {
    HumanOrigin source;
    ReviewBinding binding;
    std::optional<channel::UserRoute> task_route{};
    std::string_view batch() const { return binding.batch; }
  };
  std::vector<BoundReview> review_bindings_;

public:
  void clear() noexcept { review_bindings_.clear(); }
  void publish(HumanReplyRoute route, ReviewBinding binding, bool admitted, std::optional<channel::UserRoute> task_route, std::string actor) {
    // The durable revision remains authoritative; a bounded recent-card
    // table resolves only issued physical selections.
    auto retired = std::ranges::remove(review_bindings_, binding.batch, &BoundReview::batch);
    review_bindings_.erase(retired.begin(), retired.end());
    if(admitted && !binding.actions.empty()) {
      if(review_bindings_.size() == review_binding_limit) review_bindings_.erase(review_bindings_.begin());
      review_bindings_.push_back({{route.scope, transfer::move(actor)}, transfer::move(binding), transfer::move(task_route)});
    }
  }

  std::optional<ReviewRequest> select(HumanInteractionSelection selection, HumanOrigin source, std::optional<channel::UserRoute> actual) const {
    if(selection.kind != HumanInteractionKind::memory_review) return {};
    auto found = std::ranges::find(review_bindings_, selection.id, &BoundReview::batch);
    if(found == review_bindings_.cend()) return {};
    if(found->task_route) {
      if(!actual || found->task_route->endpoint != actual->endpoint || found->task_route->channel != actual->channel ||
         found->task_route->scope != actual->scope)
        return {};
    } else if(!found->source.matches(&source)) return {};
    using Choice = std::pair<std::string, ReviewAction>;
    auto action = std::ranges::find(found->binding.actions, selection.token, &Choice::first);
    if(action == found->binding.actions.cend() || action->second.input_required != selection.input.has_value()) return {};
    auto decision = action->second;
    if(selection.input) decision.input.emplace(std::exchange(selection.input, {}).value());
    else decision.input.reset();
    return ReviewRequest{std::exchange(selection.id, {}), transfer::move(decision)};
  }
};
}
