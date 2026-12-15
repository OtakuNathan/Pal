#pragma once
#include "../control/model_selection_commit.hpp"
namespace portal::pal_live {
class ModelSelectionCommit {
    ::pal::native_v1::control::SelectionCommit owner_;

  public:
    explicit ModelSelectionCommit(::pal::native_v1::control::SelectionIdentity identity)
        : owner_(std::move(identity)) {}
    ::pal::native_v1::control::SelectionReceipt
    settle(::pal::native_v1::control::SelectionEffect effect) noexcept {
        return owner_.settle(effect);
    }
    ::pal::native_v1::control::SelectionReceipt
    authorize(::pal::native_v1::control::SelectionConfiguration actual) noexcept {
        return owner_.authorize(std::move(actual));
    }
};
}
