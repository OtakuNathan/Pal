#pragma once
#include <uv.h>
#include <lease/lease.hpp>
namespace pal::native_v1::bootstrap::sidecar_host {
using Id = std::uint64_t;
struct OwnerLoop final {
    mutable uv_loop_t loop{};
    mutable Id issued{};
    Id issue() const noexcept {
        return issued == UINT64_MAX ? 0 : ++issued;
    }
    Id now() const noexcept {
        return uv_now(&loop);
    }
};
using Loop = lease::access::shared_access<OwnerLoop const>;

}
