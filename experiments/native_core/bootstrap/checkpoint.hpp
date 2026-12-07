#pragma once
#include <string>

namespace pal::native_v1::persistence {
struct Reply;
}
namespace pal::native_v1::bootstrap {
[[nodiscard]] persistence::Reply read_checkpoint(std::string root) noexcept;
// Local diagnostic command. It does not expose checkpoint payloads or keys.
int check_checkpoint(std::string root);
}
