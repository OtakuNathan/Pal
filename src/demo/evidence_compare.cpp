#include "evidence_compare.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <optional>
#include <tuple>

namespace pal::native_v1::demo {
namespace {

constexpr EvidenceLane kLanes[] = {
    EvidenceLane::resident, EvidenceLane::history,  EvidenceLane::provider, EvidenceLane::tool,
    EvidenceLane::outbox,   EvidenceLane::delivery, EvidenceLane::closure};

std::string lower_ascii(std::string value) {
    for (char& character : value) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return value;
}

std::string describe_id(EvidenceId const& id) {
    return "incarnation " + std::to_string(id.incarnation) + " " + std::string{lane_name(id.lane)} +
           " #" + std::to_string(id.ordinal);
}

std::optional<std::size_t> first_differing_offset(std::string const& left,
                                                  std::string const& right) {
    std::size_t const shared = std::min(left.size(), right.size());
    for (std::size_t index = 0; index < shared; ++index) {
        if (left[index] != right[index]) {
            return index;
        }
    }
    if (left.size() == right.size()) {
        return std::nullopt;
    }
    return shared;
}

void add_difference(EvidenceComparison& comparison, std::string text) {
    comparison.matched = false;
    if (comparison.differences.size() < kMaxDifferences) {
        comparison.differences.push_back(std::move(text));
    } else if (comparison.differences.size() == kMaxDifferences) {
        comparison.differences.push_back("further differences suppressed after " +
                                         std::to_string(kMaxDifferences) + " entries");
    }
}

// Identity is checked before any record: a stream that describes a different
// fixture or different corpus bytes is not a comparable stream at all.
void check_header(EvidenceComparison& comparison, std::string_view side,
                  EvidenceHeader const& header, FixtureCorpus const& corpus) {
    if (header.selection.script != corpus.selection.script ||
        header.selection.wire != corpus.selection.wire) {
        add_difference(comparison, std::string{side} +
                                       " evidence selection does not match the selected fixture");
    }
    if (lower_ascii(header.corpus_sha256) != lower_ascii(corpus.sha256)) {
        add_difference(comparison,
                       std::string{side} + " evidence corpus digest '" + header.corpus_sha256 +
                           "' does not match the verified digest '" + corpus.sha256 + "'");
    }
}

std::string describe_record_difference(EvidenceRecord const& native,
                                       EvidenceRecord const& reference) {
    std::string text = "record " + describe_id(native.id) + " differs";
    if (!(native.causes == reference.causes)) {
        text += ": causes differ (native " + std::to_string(native.causes.size()) + ", reference " +
                std::to_string(reference.causes.size()) + ")";
    }
    if (native.payload != reference.payload) {
        auto const offset = first_differing_offset(native.payload, reference.payload);
        text += ": payload bytes differ at offset " + std::to_string(offset.value_or(0)) +
                " (native " + std::to_string(native.payload.size()) + " bytes, reference " +
                std::to_string(reference.payload.size()) + " bytes)";
    }
    return text;
}

} // namespace

std::string_view lane_name(EvidenceLane lane) {
    switch (lane) {
    case EvidenceLane::resident:
        return "resident";
    case EvidenceLane::history:
        return "history";
    case EvidenceLane::provider:
        return "provider";
    case EvidenceLane::tool:
        return "tool";
    case EvidenceLane::outbox:
        return "outbox";
    case EvidenceLane::delivery:
        return "delivery";
    case EvidenceLane::closure:
        return "closure";
    }
    return "unknown";
}

std::span<EvidenceLane const> all_lanes() {
    return kLanes;
}

EvidenceComparison compare_evidence(EvidenceReader& native, EvidenceReader& reference,
                                    FixtureCorpus const& corpus) {
    EvidenceComparison comparison;
    check_header(comparison, "native", native.header(), corpus);
    check_header(comparison, "reference", reference.header(), corpus);

    std::map<EvidenceLane, LaneTally> tallies;
    for (EvidenceLane const lane : kLanes) {
        tallies.emplace(lane, LaneTally{lane, 0, 0});
    }

    // Reader order is already canonical. Consume an unmatched ID once, rather
    // than shifting the other stream and comparing unrelated observations.
    auto key = [](EvidenceId const& id) { return std::tuple{id.incarnation, id.lane, id.ordinal}; };
    std::map<EvidenceLane, std::uint64_t> lane_differences;
    std::uint64_t suppressed = 0;
    auto note = [&](EvidenceLane lane, auto describe) {
        comparison.matched = false;
        // Leave room for provider/closure diagnostics even if every resident
        // record differs. Suppression never affects the verdict or lane counts.
        if (++lane_differences[lane] <= 2) {
            add_difference(comparison, describe());
        } else {
            ++suppressed;
        }
    };
    auto left = native.next();
    auto right = reference.next();
    while (left || right) {
        if (left && (!right || key(left->id) < key(right->id))) {
            ++tallies[left->id.lane].native_records;
            note(left->id.lane, [&] {
                return std::string{right ? "missing reference record "
                                         : "reference stream ended before the native stream at "} +
                       describe_id(left->id);
            });
            left = native.next();
        } else if (right && (!left || key(right->id) < key(left->id))) {
            ++tallies[right->id.lane].reference_records;
            note(right->id.lane, [&] {
                return std::string{left ? "missing native record "
                                        : "native stream ended before the reference stream at "} +
                       describe_id(right->id);
            });
            right = reference.next();
        } else {
            ++tallies[left->id.lane].native_records;
            ++tallies[right->id.lane].reference_records;
            ++comparison.compared_records;
            if (!(*left == *right)) {
                note(left->id.lane, [&] { return describe_record_difference(*left, *right); });
            }
            left = native.next();
            right = reference.next();
        }
    }
    if (suppressed) {
        add_difference(comparison,
                       std::to_string(suppressed) +
                           " further record differences omitted (two details per lane)");
    }

    for (EvidenceLane const lane : kLanes) {
        comparison.lanes.push_back(tallies[lane]);
    }
    return comparison;
}

} // namespace pal::native_v1::demo
