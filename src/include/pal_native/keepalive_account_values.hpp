#pragma once
#include <cstdint>
#include <string>

namespace pal::native_v1::model::keepalive {
struct Terms {
    double read = 0, write = 0, output = 0, price = 0;
    std::uint64_t ttl = 0, output_limit = 0;
};
struct Usage {
    std::uint64_t input = 0, uncached = 0, cached = 0, written = 0, output = 0;
    bool final = false, partition = false, output_reported = false, anomaly = false,
         cost_reported = false;
    double cost = 0;
};
enum class Action : std::uint8_t {
    capture,
    clear,
    snapshot,
    begin,
    current,
    settle,
    claim,
    valid,
    consume,
    retire
};
enum class Decision : std::uint8_t { stop, heartbeat, compact };
enum class Code : std::uint8_t { ok, invalid, capacity, closed };
struct Command {
    Action action;
    std::uint64_t id = 0;
    std::string epoch{}, binding{};
    double now = 0, started = 0;
    Terms terms{};
    Usage usage{};
    bool accepted = false;
    std::string provider{}, rejection{};
    std::uint64_t carrier = 0;
};
struct Receipt {
    Code code = Code::ok;
    bool accepted = false;
    std::uint64_t id = 0, attempts = 0, renewals = 0, budget = 0, target = 0, uncached = 0;
    double expires = 0, spent = 0, last_cost = 0;
    Terms terms{};
    Decision decision = Decision::stop;
    std::string stopped{};
    bool in_flight = false, claimed = false, release_carrier = false;
};
}
