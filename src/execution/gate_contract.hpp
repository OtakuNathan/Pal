#pragma once
#include <cstdint>
#include <cstddef>

namespace pal::native_v1::execution {
enum class GateMode : int { shared = 1, exclusive = 2 };
enum class GateCode : int {
    ok = 0,
    invalid = 1,
    full = 2,
    closed = 3,
    wrong_ticket = 4,
    unavailable = 5,
    wrong_phase = 6,
    io_error = 7,
    busy = 8,
    withdrawn = 9,
    conflict = 10,
    wrong_mount = 11,
    cancelled = 12,
    wrong_worker = 13
};
struct GateConfiguration {
    unsigned capacity;
    unsigned worker_capacity = 0;
};
struct GateTicketNumber {
    std::uint64_t value = 0;
};
struct GateSubmission {
    GateCode code;
    GateTicketNumber ticket;
};
struct GateSnapshot {
    GateCode code = GateCode::ok;
    std::size_t readers = 0;
    bool writer = false;
    std::size_t waiting_readers = 0, waiting_writers = 0;
    std::uint64_t lost_receivers = 0;
};
}
