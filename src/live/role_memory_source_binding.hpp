#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../history/role_memory_source.hpp"

namespace portal::pal_live {
// Root is fixed at cold Manager composition. Source data cannot redirect
// the guard to a different database or invoke any other operation.
class RoleMemorySourceValidation {
    const bool valid_;
    const std::string root_;

  public:
    RoleMemorySourceValidation(unsigned version, std::string root)
        : valid_(version == ::pal::native_v1::history::role_memory_source::contract_version),
          root_(::pal::native_v1::transfer::move(root)) {}
    ::pal::native_v1::history::role_memory_source::Receipt
    observe(std::string source) const noexcept;
};
}
