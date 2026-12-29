#pragma once

#include "pal_native/fixture_contract.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pal::native_v1::demo {

// One difference list is bounded: a long mismatch must not grow the report without
// limit, and the first difference is the one that identifies the defect.
inline constexpr std::size_t kMaxDifferences = 16;

struct LaneTally {
    EvidenceLane lane;
    std::uint64_t native_records;
    std::uint64_t reference_records;
};

struct EvidenceComparison {
    bool matched{true};
    std::uint64_t compared_records{0};
    std::vector<std::string> differences;
    std::vector<LaneTally> lanes; // all lanes, declaration order
};

std::string_view lane_name(EvidenceLane lane);

// Every evidence lane in declaration order, which is also the reader order.
std::span<EvidenceLane const> all_lanes();

// Field-for-field comparison of two validated v1 streams for the selected corpus.
// Both headers must name the selected fixture and carry the same corpus digest
// (origin is checked by read_evidence, never used to excuse a difference), then
// every ID must occur in both streams in reader order. Each pair must have the
// same sorted causal references and exact payload bytes. Unpaired IDs are
// differences; both streams are drained for exact lane counts. Exceptions from
// header()/next() propagate: an unreadable artifact is the caller's difference to
// report, never an empty comparable stream.
EvidenceComparison compare_evidence(EvidenceReader& native, EvidenceReader& reference,
                                    FixtureCorpus const& corpus);

} // namespace pal::native_v1::demo
