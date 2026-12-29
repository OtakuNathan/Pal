#pragma once
#include "pal_native/archive_outbox.hpp"
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace pal::native_v1::persistence::archive_reference {
enum class Code { ok, legacy_comparison, invalid, invalid_zone, calendar_range, limit };
struct Request {
    std::string operation, incarnation, stamp, timezone, directory;
};
struct Prepared {
    Code code{};
    std::string header;
    std::optional<archive_outbox::PreparedBatch> batch;
};
// Rows are the detached, finalized native visibility projection. This
// operation authors only the searchable archive and its lookup metadata.
[[nodiscard]] Prepared prepare(Request request, nlohmann::ordered_json rows) noexcept;
struct ResetRequest {
    std::string operation, incarnation, timezone;
};
struct ResetPrepared {
    Code code{};
    std::optional<archive_outbox::PreparedBatch> batch;
    std::string legacy_rows;
};
// Reset needs no calendar preview; it binds the same finalized rows to
// the old incarnation and defers all date work to authenticated publication.
[[nodiscard]] ResetPrepared prepare_reset(ResetRequest request,
                                          nlohmann::ordered_json rows) noexcept;
}
