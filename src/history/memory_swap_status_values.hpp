#pragma once
#include <string>
namespace pal::native_v1::memory::l3_inventory {
enum class SwapControl { inspect, pause, resume, start };
struct SwapStatusQuery {
    std::string job_id;
    SwapControl action = SwapControl::inspect;
    std::string stamp{};
    std::string provider{};
};
struct SwapStatusSnapshot {
    std::string job, generation, provider;
    bool activated, failed;
    bool pause_committed = false;
    std::string identity;
    bool running = false;
};
// The physical and catalogue receipts remain independent: an admitted
// launch may have cleared pause even when its next transaction refused.
struct SwapWorkerFault {
    std::string diagnostic;
    int stage = 0, system = 0, sqlite = 0, cleanup = 0, extent = 0, physical = 0, launch_extent = 0,
        work_error = 0;
    std::string job_id{};
};
}
