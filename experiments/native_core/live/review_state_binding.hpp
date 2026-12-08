#pragma once
#include "../history/review_state.hpp"

namespace portal::pal_live {
class MemoryReviewState {
  const bool valid_;
  using Reply = ::pal::native_v1::memory::review_state::Reply;
  template <class F, class... Args> Reply invoke(F function, Args... args) const {
    if(!valid_) return {::pal::native_v1::memory::review_state::Code::invalid_version, "unsupported native memory review state contract"};
    return function(std::move(args)...);
  }

public:
  explicit MemoryReviewState(unsigned version) : valid_(version == 2) {}
  Reply create(std::string batch, std::string provider, std::string source, std::string route, std::string candidates, bool legacy) const {
    return invoke(::pal::native_v1::memory::review_state::create, std::move(batch), std::move(provider), std::move(source), std::move(route),
                  std::move(candidates), legacy);
  }
  Reply check_owner(::pal::native_v1::memory::review_state::OwnerCheck value) const {
    return invoke(::pal::native_v1::memory::review_state::check_owner, std::move(value));
  }
  Reply select_pending(::pal::native_v1::memory::review_state::PendingQuery value) const {
    return invoke(::pal::native_v1::memory::review_state::select_pending, std::move(value));
  }
  Reply requests(std::string state, std::string source_task) const {
    return invoke(::pal::native_v1::memory::review_state::requests, std::move(state), std::move(source_task));
  }
  Reply resume(std::string state, std::string route) const {
    return invoke(::pal::native_v1::memory::review_state::resume, std::move(state), std::move(route));
  }
  Reply apply(std::string state, ::pal::native_v1::memory::review_state::Action value) const {
    return invoke(::pal::native_v1::memory::review_state::apply, std::move(state), std::move(value));
  }
  Reply submit(std::string state, ::pal::native_v1::memory::review_state::Action value, unsigned requests, std::string digest) const {
    return invoke(::pal::native_v1::memory::review_state::submit, std::move(state), std::move(value), requests, std::move(digest));
  }
  Reply check_submission(std::string state, std::string digest) const {
    return invoke(::pal::native_v1::memory::review_state::check_submission, std::move(state), std::move(digest));
  }
  Reply finish(std::string state, std::string refs, std::string result) const {
    return invoke(::pal::native_v1::memory::review_state::finish, std::move(state), std::move(refs), std::move(result));
  }
  Reply fail(std::string state, std::string diagnostic, std::string result) const {
    return invoke(::pal::native_v1::memory::review_state::fail, std::move(state), std::move(diagnostic), std::move(result));
  }
};
}
