#pragma once
#include "../execution/gate_contract.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace pal::native_v1::control {
// Read-only, detached configuration view from one committed generation.
// No plugin callback payload is needed to observe names or alias counts.
struct RegistryStatus {
    execution::GateCode code = execution::GateCode::invalid;
    std::uint64_t generation = 0, alias_count = 0;
    std::vector<std::string> commands;
};

}
