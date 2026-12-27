#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/storage/owner.hpp"
#include <cstdint>
#include <exception>
#include <memory>
#include <utility>

namespace pal::native_v1::bootstrap {
// A loop owner retains its callbacks. A copied FF receiver only needs the
// owner's read grant and the ticket. Reserve and take are loop-affine.
// Detach the node before calling out, including on synchronous completion.
template <class Callback> class LoopCallbacks final {
    struct Node {
        std::uint64_t ticket;
        Callback callback;
        std::unique_ptr<Node> next{};
    };
    mutable std::unique_ptr<Node> pending_;
    mutable std::uint64_t next_ = 1;

  public:
    LoopCallbacks() = default;
    LoopCallbacks(LoopCallbacks const&) = delete;
    LoopCallbacks& operator=(LoopCallbacks const&) = delete;
    bool busy() const noexcept {
        return bool(pending_);
    }
    [[nodiscard]] std::uint64_t reserve(Callback callback) const noexcept {
        if (!next_)
            return 0;
        auto entry = storage::try_owner<Node>(next_, transfer::move(callback));
        if (!entry)
            return 0;
        entry->next.reset(pending_.release());
        pending_.reset(entry.release());
        return next_++;
    }
    Callback take(std::uint64_t ticket) const noexcept {
        auto* link = &pending_;
        while (*link && (*link)->ticket != ticket)
            link = &(*link)->next;
        if (!*link)
            std::terminate(); // internal FF ticket must be live exactly once
        auto callback = std::exchange((*link)->callback, {});
        auto successor = std::exchange((*link)->next, {});
        link->reset(successor.release());
        return callback;
    }
};
}
