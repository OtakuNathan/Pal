#pragma once
#include <string>
#include <vector>

namespace pal::native_v1::channel {
// Detached human presentation only: no callback payload, model tool,
// credentials, or domain authority. Derived from committed Control routes.
struct CommandMenuEntry {
    std::string name, description;
};
struct CommandMenu {
    std::vector<CommandMenuEntry> entries;
};
}
