#pragma once
#include "secret_file.hpp"
#include "pal_native/lane_invocation.hpp"
#include "pal_native/io_port.hpp"

namespace pal::native_v1::security {
struct SecretNumber {
    std::uint64_t value = 0;
};
struct AcquireSecret {
    SecretRef ref;
    std::uint32_t wait_ms = 0; // bounded external-lock wait; zero is one attempt
};
struct CommitSecret {
    SecretNumber id;
    std::string value;
};
struct ReleaseSecret {
    SecretNumber id;
};
using SecretCommand = std::variant<AcquireSecret, CommitSecret, ReleaseSecret>;
struct SecretAcquired {
    SecretNumber id;
    std::string value;
};
struct SecretCommitted {
    SecretNumber id;
};
struct SecretReleased {
    SecretNumber id;
};
using SecretReply = std::variant<SecretAcquired, SecretCommitted, SecretReleased, StoreFailure>;
// Provider-neutral transactional record mechanism. The caller owns the
// intent and is responsible for exact release/commit after every acquire.
struct SecretIo {
  private:
    using Self = SecretIo;
    struct Operations {
        lane::Invocation<SecretReply> (*exchange)(Self*, SecretCommand);
        StoreStatus (*abandon_unsubmitted)(Self*, SecretNumber) noexcept;
    };
    template <class> friend class ::pal::native_v1::IoPort;
    Operations const* const ops_;
    explicit SecretIo(Operations const* ops) noexcept : ops_(ops) {}
    ~SecretIo() = default;
    SecretIo(SecretIo const&) = delete;
    SecretIo& operator=(SecretIo const&) = delete;
    template <class Box> static consteval Operations bind() {
        return {[](Self* self, SecretCommand command) -> lane::Invocation<SecretReply> {
                    return Box::get(self)->exchange(transfer::move(command));
                },
                [](Self* self, SecretNumber id) noexcept -> StoreStatus {
                    static_assert(
                        noexcept(Box::get(self)->abandon_unsubmitted(transfer::move(id))));
                    return Box::get(self)->abandon_unsubmitted(transfer::move(id));
                }};
    }

  public:
    lane::Invocation<SecretReply> exchange(SecretCommand command) {
        return ops_->exchange(this, transfer::move(command));
    }
    // Only an unsubmitted finishing invocation may release this exact lock.
    // This never cancels physical IO or commits a value.
    StoreStatus abandon_unsubmitted(SecretNumber id) noexcept {
        return ops_->abandon_unsubmitted(this, transfer::move(id));
    }
};
}
