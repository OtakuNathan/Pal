#pragma once
#include "pal_native/http.hpp"
namespace pal::native_v1::model {
struct AccessAuthorization {
    std::vector<http::Header> headers;
    // Opaque model-issued connection affinity. It is not a token or a
    // provider name, and is never interpreted by the resident/transport.
    std::string binding;
};
enum class AccessPauseReceipt : std::uint8_t { not_required, persisted, failed };
struct AccessFailureEvidence {
    std::string profile, code, parameter{}, request_id{};
    std::optional<unsigned> status{};
    bool retryable = false;
    AccessPauseReceipt pause = AccessPauseReceipt::not_required;
};
}
