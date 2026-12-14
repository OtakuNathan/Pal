#pragma once
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::ir {
// The old serialized record can still carry owner data. It is deliberately
// not a property of the semantic request or the shape ABI.
struct LegacyRequestRecord {
    RequestRef semantic;
    Json owner_metadata;
};

[[nodiscard]] Result<LegacyRequestRecord> decode_request_record(Json, std::size_t reserve_hint = 0);
[[nodiscard]] Result<Json> encode_request_record(Request const&, Json owner_metadata);
}
