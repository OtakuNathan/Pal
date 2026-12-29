#pragma once
#include "transfer.hpp"
#include <lease/lease.hpp>
#include <optional>
#include <utility>

namespace pal::native_v1 {
// One physical operation per slot. Delivery and collection run on the
// same owner loop. Only the sender's read lease crosses the callback
// boundary. Its private backlink never leaves this immovable owner.
template <class T, class... Decorators> class LoopInbox final {
    struct Cell {
        std::optional<T> result;
    } cell_;
    lease::access::exclusive_access<Cell> writer_{lease::access::make_rw(cell_)};
    class Sender final {
        LoopInbox* const target_;

      public:
        explicit Sender(LoopInbox* target) noexcept : target_(target) {}
        Sender(Sender const&) = delete;
        void send(T value) const noexcept {
            target_->writer_->result.emplace(transfer::move(value));
        }
    };
    Sender const sender_{this};
    lease::access::shared_access<Sender const, Decorators...> route_{
        lease::access::make_ro<Decorators...>(sender_)};

  public:
    using Route = lease::access::shared_access<Sender const, Decorators...>;
    LoopInbox() = default;
    LoopInbox(LoopInbox const&) = delete;
    [[nodiscard]] auto route() const noexcept {
        return route_;
    }
    [[nodiscard]] auto read() const noexcept {
        return writer_.borrow_ro();
    }
    [[nodiscard]] bool ready() const noexcept {
        return read()->result.has_value();
    }
    [[nodiscard]] std::optional<T> take() noexcept {
        return std::exchange(writer_->result, std::nullopt);
    }
};
}
