#pragma once
#include <system_error>
namespace pal::native_v1::model {
// Explicit, trusted prebuilt native modules. Same compiler/stdlib/Portal ABI
// is required; this is not an untrusted plugin sandbox or a remote loader.
enum class RegistryCode {
    ok,
    wrong_owner,
    closed,
    invalid_identity,
    invalid_path,
    open_failed,
    entry_missing,
    abi_mismatch,
    bind_refused,
    bound_with_work,
    missing,
    capacity,
    invariant
};
struct RegistryStatus {
    RegistryCode code = RegistryCode::ok;
    std::error_code system{};
    explicit operator bool() const noexcept {
        return code == RegistryCode::ok;
    }
};
template <class T> struct RegistryValue {
    RegistryStatus status{};
    T value{};
    explicit operator bool() const noexcept {
        return bool(status);
    }
};
struct RegistryJoin {
    RegistryStatus status{};
    bool joined = false;
    explicit operator bool() const noexcept {
        return bool(status) && joined;
    }
};
}
