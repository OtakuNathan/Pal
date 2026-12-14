#pragma once
#include <cstdint>
namespace pal::native_v1::kernel {
enum class ModuleCode;
enum class PortCode;
}
namespace pal::native_v1::bootstrap::configuration {
enum class Domain : std::uint64_t { identity = 1, control, model, memory, plugins };
enum class Stage { declaration, module, port, binding, admission, settlement, retirement };
struct Fault {
    Stage stage;
    kernel::ModuleCode module{};
    kernel::PortCode port{};
};
}
