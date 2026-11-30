#include "evidence_compare.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <optional>

namespace pal::native_v1::demo {
namespace {

constexpr EvidenceLane kLanes[] = {EvidenceLane::resident, EvidenceLane::history,
    EvidenceLane::provider, EvidenceLane::tool, EvidenceLane::outbox, EvidenceLane::delivery,
    EvidenceLane::closure};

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

std::optional<std::size_t> first_differing_offset(std::string const& left, std::string const& right) {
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
        add_difference(comparison, std::string{side} + " evidence selection does not match the selected fixture");
    }
    if (lower_ascii(header.corpus_sha256) != lower_ascii(corpus.sha256)) {
        add_difference(comparison, std::string{side} + " evidence corpus digest '" + header.corpus_sha256 +
                "' does not match the verified digest '" + corpus.sha256 + "'");
    }
}

std::string describe_record_difference(EvidenceRecord const& native, EvidenceRecord const& reference) {
    std::string text = "record " + describe_id(native.id) + " differs";
    if (!(native.id == reference.id)) {
        text += ": reference record is " + describe_id(reference.id);
    }
    if (!(native.causes == reference.causes)) {
        text += ": causes differ (native " + std::to_string(native.causes.size()) + ", reference " +
            std::to_string(reference.causes.size()) + ")";
    }
    if (native.payload != reference.payload) {
        auto const offset = first_differing_offset(native.payload, reference.payload);
        text += ": payload bytes differ at offset " + std::to_string(offset.value_or(0)) + " (native " +
            std::to_string(native.payload.size()) + " bytes, reference " +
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

    while (true) {
        std::optional<EvidenceRecord> const native_record = native.next();
        std::optional<EvidenceRecord> const reference_record = reference.next();
        if (!native_record && !reference_record) {
            break;
        }
        if (!native_record) {
            add_difference(comparison, "native stream ended before the reference stream at " +
                    describe_id(reference_record->id));
            break;
        }
        if (!reference_record) {
            add_difference(comparison, "reference stream ended before the native stream at " +
                    describe_id(native_record->id));
            break;
        }
        ++tallies[native_record->id.lane].native_records;
        ++tallies[reference_record->id.lane].reference_records;
        ++comparison.compared_records;
        if (!(*native_record == *reference_record)) {
            add_difference(comparison, describe_record_difference(*native_record, *reference_record));
        }
    }

    for (EvidenceLane const lane : kLanes) {
        comparison.lanes.push_back(tallies[lane]);
    }
    return comparison;
}

} // namespace pal::native_v1::demo
