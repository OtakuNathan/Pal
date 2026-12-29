#pragma once
#include <cstdint>
#include <string>

namespace pal::native_v1::model::reminder {
enum class Action : std::uint8_t { success, renew, snapshot };
enum class Code : std::uint8_t { ok, invalid, closed, capacity };
struct Basis {
    std::string scope, binding, epoch{}, endpoint{}, model{}, provider{}, source{};
    std::uint64_t ttl = 0, estimate = 0;
    double planned = 0.;
};
struct Command {
    Action action;
    Basis basis;
    double now = 0.;
    std::string utc{};
    bool input_reported = false;
    std::uint64_t input = 0, maximum = 0;
};
struct Receipt {
    Code code = Code::ok;
    bool present = false, eligible = false, provider_tokens = false;
    Basis basis{};
    std::uint64_t context_tokens = 0;
    double remaining = 0.;
    std::string utc{};
};
}
