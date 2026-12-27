#pragma once
#include "secret_file.hpp"
#include "pal_native/lane_invocation.hpp"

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
    virtual lane::Invocation<SecretReply> exchange(SecretCommand) = 0;
    // Only a refused, unsubmitted finishing invocation may use this exact
    // local release. It never cancels a physical file operation or commits.
    virtual StoreStatus abandon_unsubmitted(SecretNumber) noexcept = 0;
    virtual ~SecretIo() = default;
};
}
