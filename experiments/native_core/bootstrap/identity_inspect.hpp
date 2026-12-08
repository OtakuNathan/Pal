#pragma once
#include "../identity/service.hpp"

namespace pal::native_v1::bootstrap {
using IdentityInspection = std::variant<std::string, identity::StorageReply>;
// The caller holds the offline runtime lease; this is read-only storage.
[[nodiscard]] IdentityInspection inspect_identity(std::string database);
}
