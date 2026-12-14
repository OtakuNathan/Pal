#pragma once
#include "../history/review_presentation.hpp"
#include "../history/review_request_batch.hpp"

namespace portal::pal_live {
class MemoryReviewState {
    const bool valid_;
    using Reply = ::pal::native_v1::memory::review_state::Reply;
    template <class F, class... Args> Reply invoke(F function, Args... args) const {
        if (!valid_)
            return {::pal::native_v1::memory::review_state::Code::invalid_version,
                    "unsupported native memory review state contract"};
        return function(std::move(args)...);
    }

  public:
    explicit MemoryReviewState(unsigned version) : valid_(version == 5) {}
    Reply create(std::string batch, std::string provider, std::string source, std::string route,
                 std::string candidates, bool legacy) const {
        return invoke(::pal::native_v1::memory::review_state::create, std::move(batch),
                      std::move(provider), std::move(source), std::move(route),
                      std::move(candidates), legacy);
    }
    Reply check_owner(::pal::native_v1::memory::review_state::OwnerCheck value) const {
        return invoke(::pal::native_v1::memory::review_state::check_owner, std::move(value));
    }
    Reply select_pending(::pal::native_v1::memory::review_state::PendingQuery value) const {
        return invoke(::pal::native_v1::memory::review_state::select_pending, std::move(value));
    }
    ::pal::native_v1::memory::review_state::BatchReply requests(std::string state,
                                                                std::string source_task) const {
        using namespace ::pal::native_v1::memory::review_state;
        if (!valid_)
            return {
                Code::invalid_version, "unsupported native memory review state contract", {}, {}};
        return request_batch(std::move(state), std::move(source_task));
    }
    Reply resume(std::string state, std::string route) const {
        return invoke(::pal::native_v1::memory::review_state::resume, std::move(state),
                      std::move(route));
    }
    Reply apply(std::string state, ::pal::native_v1::memory::review_state::Action value) const {
        return invoke(::pal::native_v1::memory::review_state::apply, std::move(state),
                      std::move(value));
    }
    Reply submit(std::string state, ::pal::native_v1::memory::review_state::Action value,
                 unsigned requests, std::string digest) const {
        return invoke(::pal::native_v1::memory::review_state::submit, std::move(state),
                      std::move(value), requests, std::move(digest));
    }
    Reply check_submission(std::string state, std::string digest) const {
        return invoke(::pal::native_v1::memory::review_state::check_submission, std::move(state),
                      std::move(digest));
    }
    Reply should_reconcile(std::string raw) const {
        return invoke(::pal::native_v1::memory::review_state::should_reconcile, std::move(raw));
    }
    Reply matches_provider(std::string raw, std::string provider, bool available) const {
        return invoke(::pal::native_v1::memory::review_state::matches_provider, std::move(raw),
                      std::move(provider), available);
    }
    Reply reconcile(std::string raw, std::string digest, std::string receipt_digest,
                    std::string refs) const {
        return invoke(::pal::native_v1::memory::review_state::reconcile, std::move(raw),
                      std::move(digest), std::move(receipt_digest), std::move(refs));
    }
    Reply project_panel(std::string raw,
                        ::pal::native_v1::memory::review_state::PanelFacts facts) const {
        return invoke(::pal::native_v1::memory::review_state::project_panel, std::move(raw),
                      std::move(facts));
    }
    Reply finish(std::string state, std::string refs, std::string result) const {
        return invoke(::pal::native_v1::memory::review_state::finish, std::move(state),
                      std::move(refs), std::move(result));
    }
    Reply fail(std::string state, std::string diagnostic, std::string result) const {
        return invoke(::pal::native_v1::memory::review_state::fail, std::move(state),
                      std::move(diagnostic), std::move(result));
    }
};
}
