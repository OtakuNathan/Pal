#pragma once
#include "../history/role_memory_source.hpp"

namespace portal::pal_live {
// Root is fixed at cold Manager composition. Source data cannot redirect
// the guard to a different database or invoke any other operation.
class RoleMemorySourceValidation {
  const bool valid_;
  const std::string root_;

public:
  RoleMemorySourceValidation(unsigned version, std::string root)
      : valid_(version == ::pal::native_v1::history::role_memory_source::contract_version), root_(std::move(root)) {}
  ::pal::native_v1::history::role_memory_source::Receipt observe(std::string source) const {
    namespace guard = ::pal::native_v1::history::role_memory_source;
    if(!valid_) return {guard::Code::invalid_version};
    return guard::verify(root_, std::move(source));
  }
};
}
