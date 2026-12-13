#pragma once
#include <optional>
#include <cstdint>
#include <string>
#include <vector>

namespace pal::native_v1::persistence::archive_calendar {
enum class Code { ok, invalid_zone, out_of_range };
struct Query {
    std::string timezone;
    std::vector<std::optional<std::string>> timestamps;
};
struct Receipt {
    Code code{};
    std::size_t index{};
    std::vector<std::string> days;
};
// Unknown/naive historical timestamps are explicitly undated. An invalid
// named zone or representability failure refuses the complete query.
struct Now {
    std::string recorded_at;
    std::uint64_t epoch_seconds{};
};
[[nodiscard]] std::optional<Now> now() noexcept;
[[nodiscard]] Receipt resolve(Query value) noexcept;
struct TimedReceipt {
    Code code{};
    std::size_t index{};
    std::vector<std::string> days;
    std::vector<std::optional<std::int64_t>> micros;
};
// Only reference preparation requires the comparable UTC instant.
[[nodiscard]] TimedReceipt resolve_timed(Query value) noexcept;
}
