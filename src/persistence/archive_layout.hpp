#pragma once
#include "pal_native/archive_outbox.hpp"

namespace pal::native_v1::persistence::archive_outbox {
// Caller owns the runtime root. Never let a reader make a new archive look
// like legacy history by creating conversation-history before its marker.
Receipt prepare_daily_reader(std::string root) noexcept;
}
