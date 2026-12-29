#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "review_state.hpp"
#include "../persistence/legacy_display.hpp"
#include "../persistence/format.hpp"

namespace pal::native_v1::memory::review_state {
// One projection, one digest over the exact projected provider values.
// The legacy provider independently hashes the decoded request dataclasses.
struct BatchReply {
    Code code = Code::ok;
    std::string diagnostic, requests{}, digest{};
    bool requires_source_validation = false;
    std::vector<std::string> source_refs{};
};
inline BatchReply request_batch(std::string raw, std::string source_task) {
    auto state = decode(transfer::move(raw));
    if (!state)
        return {Code::malformed, "invalid durable memory review state", {}, {}};
    auto const* source = &state->value.at("source");
    bool requires_validation = source->contains("source_dependencies");
    std::vector<std::string> refs;
    if (auto found = source->find("memory_refs"); found != source->end()) {
        refs.reserve(found->size());
        for (auto ref = (*found).cbegin(); ref != (*found).cend(); ++ref)
            refs.push_back(ref->get<std::string>());
    }
    auto rows = requests_from_state(*transfer::move(state), transfer::move(source_task));
    if (rows.code != Code::ok)
        return {rows.code, std::exchange(rows.diagnostic, {}), {}, {}};
    auto canonical = persistence::legacy_display::canonical_json(rows.state);
    if (!canonical)
        return {Code::malformed, "invalid review request digest input", {}, {}};
    auto digest = persistence::sha256_text(*canonical);
    if (!digest.failure.ok())
        return {Code::malformed, "review request digest calculation failed", {}, {}};
    return {Code::ok,
            {},
            transfer::move(rows).state,
            persistence::hex(digest.value),
            requires_validation,
            transfer::move(refs)};
}
}
