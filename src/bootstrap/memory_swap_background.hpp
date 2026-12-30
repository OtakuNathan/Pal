#pragma once
#include "memory_swap_work.hpp"

namespace pal::native_v1::bootstrap::swap_work {
// One resident-affine job slot. The FF work receipt is the only authority
// to launch a continuation, issue pause, or release the provider image.
class Background final {
    struct Impl;
    std::unique_ptr<Impl> impl_;

  public:
    using Idle = std::function<void()>;
    using Diagnostic = std::function<void(memory::l3_inventory::SwapWorkerFault)>;
    Background(uv_loop_s*, std::string root, Idle, Diagnostic);
    ~Background();
    Background(Background const&) = delete;
    Background& operator=(Background const&) = delete;
    [[nodiscard]] bool valid() const noexcept {
        return bool(impl_);
    }
    [[nodiscard]] bool busy() const noexcept;
    [[nodiscard]] bool running(std::string_view id) const noexcept;
    [[nodiscard]] Enqueue start(std::string id, port::Owner<memory::index_refresh::Operation>, Done,
                                std::optional<memory::swap::RecoverySelection>) noexcept;
    [[nodiscard]] Enqueue start(std::string id,
                                port::Owner<memory::index_refresh::Operation> operation,
                                Done done) noexcept {
        return start(transfer::move(id), transfer::move(operation), transfer::move(done), {});
    }

    [[nodiscard]] Enqueue pause(std::string id, Done) noexcept;
    void stop() noexcept;
};
memory::l3_inventory::Outcome launch_outcome(Receipt);
memory::l3_inventory::Outcome pause_outcome(Receipt);
}
