#pragma once
#include "service.hpp"
#include "../persistence/format.hpp"

namespace pal::native_v1::identity {
enum class ReadOperation { inspect, refresh, prompt };
struct ReadFailure {
    persistence::Failure transport;
    std::optional<StorageReply> joined{};
};
using ReadOutcome = std::variant<ServiceReply, ReadFailure>;
}
