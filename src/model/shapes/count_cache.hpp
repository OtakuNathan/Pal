#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "wire_json.hpp"
#include "shape_validation.hpp"
#include <openssl/evp.h>
#include <array>
#include <map>

namespace pal::native_v1::model::shapes {
using CountDigest = std::array<unsigned char, 32>;
inline ShapeResult<CountDigest> count_digest(http::Request const* request) noexcept {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
        return failure(FailureKind::unavailable, Extent::not_submitted,
                       "native Count digest unavailable");
    auto append = [hash = ctx.get()](std::string_view bytes) noexcept {
        return EVP_DigestUpdate(hash, bytes.data(), bytes.size()) == 1;
    };
    if (request->chunk_body) {
        if (request->body)
            return invalid_shape_request("ambiguous native Count body");
        for (auto chunk = request->chunk_body->chunks.cbegin();
             chunk != request->chunk_body->chunks.cend(); ++chunk)
            if (!*chunk || !append(chunk->bytes()))
                return failure(FailureKind::unavailable, Extent::not_submitted,
                               "native Count digest refused");
    } else if (!request->body || !append(*request->body))
        return failure(FailureKind::unavailable, Extent::not_submitted,
                       "native Count digest refused");
    CountDigest digest{};
    unsigned length = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &length) != 1 || length != digest.size())
        return failure(FailureKind::unavailable, Extent::not_submitted,
                       "native Count digest unavailable");
    return digest;
}
// Bound to exactly one converter generation: credential, endpoint and model
// changes cannot reuse old provider evidence. Only joined success is stored.
class CountCache {
    std::map<CountDigest, std::uint64_t> values_;

  public:
    std::optional<Counted> get(CountDigest const* digest) const noexcept {
        auto found = values_.find(*digest);
        if (found == values_.end())
            return {};
        return Counted{found->second};
    }
    void remember(CountDigest digest, Counted value) {
        if (values_.size() >= 128 && !values_.contains(digest))
            values_.clear();
        values_.insert_or_assign(transfer::move(digest), value.input_tokens);
    }
};
}
