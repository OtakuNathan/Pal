#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace pal::native_v1::model::usage {
struct Identity {
    std::string endpoint, model, provider;
};
struct Facts {
    std::int64_t input{}, uncached{}, cached{}, written{}, output{}, reasoning{};
    bool reasoning_reported{};
    double cost{};
    bool reported{}, legacy_unknown{};
    std::string anomaly;
    std::vector<std::string> fields;
};
struct Configure {
    std::string scope, started_at;
};
struct Success {
    Identity identity;
    Facts value;
    std::int64_t provider_responses;
    bool accounted;
};
struct Attempt {
    Identity identity;
    std::string attempt_id;
    bool success, keepalive;
    Facts value;
    double estimated_cost;
};
struct FailedAttempt {
    Identity identity;
};
struct FailedRequest {
    std::string endpoint;
};
struct ReadSnapshot {};
using Command =
    std::variant<Configure, Success, Attempt, FailedAttempt, FailedRequest, ReadSnapshot>;
struct Report {
#define PAL_USAGE_TEXT(field) std::string field;
#define PAL_USAGE_UINT(field) std::uint64_t field{};
#define PAL_USAGE_BOOL(field) bool field{};
#define PAL_USAGE_DOUBLE(field) double field{};
#define PAL_USAGE_STRINGS(field) std::vector<std::string> field;
#include "pal_native/model_usage_report.def"
#undef PAL_USAGE_TEXT
#undef PAL_USAGE_UINT
#undef PAL_USAGE_BOOL
#undef PAL_USAGE_DOUBLE
#undef PAL_USAGE_STRINGS
};
struct Snapshot {
    std::string scope, started_at;
    Report total, keepalive;
    double estimated_keepalive_cost{}, known_cost{};
    std::vector<Report> by_endpoint;
    // Monotone owner commit revision, independent of request counts.
    std::uint64_t revision{};
};
enum class Code { ok, unavailable, invalid, overflow, busy };
struct Reply {
    Code code = Code::ok;
    bool accepted = false;
    std::optional<Snapshot> snapshot{};
};
}
