#pragma once
#include <string>
#include <vector>

namespace pal::native_v1::memory::review_coordinator {
enum class FacetKind : unsigned { receipt, validate_source, commit };
struct FacetRequest {
    FacetKind kind;
    std::string provider, batch, source{}, requests{};
    std::vector<std::string> refs{};
};
enum class FacetCode : unsigned { ok, absent, refused, unavailable };
struct FacetReply {
    FacetCode code;
    std::string digest, refs, result, status, diagnostic;
};
}
