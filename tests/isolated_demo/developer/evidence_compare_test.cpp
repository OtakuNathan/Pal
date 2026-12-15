#include "test_support.hpp"

#include "evidence_compare.hpp"

#include <cctype>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace pal::native_v1;
using namespace pal::native_v1::demo;

std::string const kDigest(64, 'a');

class FakeReader final : public EvidenceReader {
  public:
    FakeReader(EvidenceHeader header, std::vector<EvidenceRecord> records,
               bool throw_on_next = false)
        : header_{std::move(header)}, records_{std::move(records)}, throw_on_next_{throw_on_next} {}

    EvidenceHeader header() const override {
        return header_;
    }

    std::optional<EvidenceRecord> next() override {
        if (throw_on_next_) {
            throw std::runtime_error{"corrupt evidence artifact"};
        }
        if (index_ >= records_.size()) {
            return std::nullopt;
        }
        return records_[index_++];
    }

  private:
    EvidenceHeader header_;
    std::vector<EvidenceRecord> records_;
    std::size_t index_{0};
    bool throw_on_next_{false};
};

FixtureCorpus fixture() {
    return FixtureCorpus{ReplayInput{Replay::ordinary, Wire::openai_completion},
                         "/fixtures/ordinary.json", kDigest};
}

EvidenceHeader header(EvidenceOrigin origin, std::string digest = kDigest) {
    return EvidenceHeader{origin, ReplayInput{Replay::ordinary, Wire::openai_completion},
                          std::move(digest)};
}

EvidenceRecord record(std::uint64_t incarnation, EvidenceLane lane, std::uint64_t ordinal,
                      std::string payload, std::vector<EvidenceId> causes = {}) {
    return EvidenceRecord{EvidenceId{incarnation, lane, ordinal}, std::move(causes),
                          std::move(payload)};
}

std::vector<EvidenceRecord> sample_native() {
    return {record(1, EvidenceLane::resident, 1, R"([1,null,1,"queued_user"])"),
            record(1, EvidenceLane::history, 1, R"([1,null,"admission",[]])"),
            record(1, EvidenceLane::tool, 1, R"([1,1,1,"issue","call_1","shell",{}])")};
}

void identical_streams_match() {
    auto native_records = sample_native();
    auto reference_records = native_records;
    reference_records[2].causes.push_back(EvidenceId{1, EvidenceLane::history, 1});
    native_records[2].causes.push_back(EvidenceId{1, EvidenceLane::history, 1});

    FakeReader native{header(EvidenceOrigin::native), native_records};
    FakeReader reference{header(EvidenceOrigin::reference), reference_records};
    EvidenceComparison const comparison = compare_evidence(native, reference, fixture());

    demo_test::require(comparison.matched, "equal streams match");
    demo_test::require(comparison.differences.empty(), "equal streams report no difference");
    demo_test::require(comparison.compared_records == 3, "every record was compared");
    demo_test::require(comparison.lanes.size() == 7, "every lane is tallied");
    bool saw_tool = false;
    for (LaneTally const& tally : comparison.lanes) {
        if (tally.lane == EvidenceLane::tool) {
            saw_tool = true;
            demo_test::require(tally.native_records == 1, "native tool records are counted");
            demo_test::require(tally.reference_records == 1, "reference tool records are counted");
        }
    }
    demo_test::require(saw_tool, "the tool lane is present in the tally");
}

void payload_bytes_are_compared_exactly() {
    auto native_records = sample_native();
    auto reference_records = sample_native();
    reference_records[0].payload = R"([1,null,1,"queued_useR"])";
    FakeReader native{header(EvidenceOrigin::native), native_records};
    FakeReader reference{header(EvidenceOrigin::reference), reference_records};
    EvidenceComparison const comparison = compare_evidence(native, reference, fixture());

    demo_test::require(!comparison.matched, "a payload difference is a difference");
    demo_test::require(comparison.differences.size() == 1, "one difference is reported");
    demo_test::require_contains(comparison.differences.at(0), "payload bytes differ at offset",
                                "the payload difference names its offset");
    demo_test::require_contains(comparison.differences.at(0), "resident #1",
                                "the payload difference names the record");
}

void causes_are_compared() {
    auto native_records = sample_native();
    auto reference_records = sample_native();
    reference_records[1].causes = {EvidenceId{1, EvidenceLane::resident, 1}};
    FakeReader native{header(EvidenceOrigin::native), native_records};
    FakeReader reference{header(EvidenceOrigin::reference), reference_records};
    EvidenceComparison const comparison = compare_evidence(native, reference, fixture());

    demo_test::require(!comparison.matched, "a causal difference is a difference");
    demo_test::require_contains(comparison.differences.at(0), "causes differ",
                                "the difference names the causal references");
}

void identity_mismatches_are_differences_not_matches() {
    FakeReader native{header(EvidenceOrigin::native, std::string(64, 'a')), sample_native()};
    FakeReader reference{header(EvidenceOrigin::reference, std::string(64, 'b')), sample_native()};
    EvidenceComparison const comparison = compare_evidence(native, reference, fixture());
    demo_test::require(!comparison.matched, "a digest mismatch is never a match");
    demo_test::require_contains(comparison.differences.at(0), "corpus digest",
                                "the digest difference names the corpus digest");

    // Digest comparison is case-insensitive hex, not case-sensitive text.
    std::string upper_digest(64, 'a');
    for (char& character : upper_digest) {
        character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
    }
    FakeReader upper_native{header(EvidenceOrigin::native, upper_digest), sample_native()};
    FakeReader upper_reference{header(EvidenceOrigin::reference), sample_native()};
    EvidenceComparison const equal = compare_evidence(upper_native, upper_reference, fixture());
    demo_test::require(equal.matched, "the same digest in other hex case still matches");
}

void different_fixture_selection_is_a_difference() {
    auto native_records = sample_native();
    FakeReader native{EvidenceHeader{EvidenceOrigin::native,
                                     ReplayInput{Replay::ordinary, Wire::anthropic_messages},
                                     kDigest},
                      native_records};
    FakeReader reference{header(EvidenceOrigin::reference), native_records};
    EvidenceComparison const comparison = compare_evidence(native, reference, fixture());
    demo_test::require(!comparison.matched, "a different wire selection is a difference");
    demo_test::require_contains(comparison.differences.at(0), "selection",
                                "the difference names the selection");
}

void an_unpaired_record_is_a_difference() {
    auto native_records = sample_native();
    auto reference_records = sample_native();
    reference_records.push_back(record(1, EvidenceLane::closure, 1, R"([1,null,"completed"])"));
    FakeReader native{header(EvidenceOrigin::native), native_records};
    FakeReader reference{header(EvidenceOrigin::reference), reference_records};
    EvidenceComparison const comparison = compare_evidence(native, reference, fixture());
    demo_test::require(!comparison.matched, "an extra reference record is a difference");
    demo_test::require_contains(comparison.differences.at(0), "native stream ended before",
                                "the difference names the shorter stream");
    demo_test::require_contains(comparison.differences.at(0), "closure #1",
                                "the difference names the unpaired record");
}

void early_lane_mismatches_do_not_hide_later_lanes() {
    auto native_records = sample_native();
    auto reference_records = native_records;
    auto extra = reference_records.begin() + 1;
    for (std::uint64_t ordinal = 2; ordinal <= 24; ++ordinal) {
        extra =
            reference_records.insert(extra, record(1, EvidenceLane::resident, ordinal, "extra")) +
            1;
    }
    native_records.push_back(record(1, EvidenceLane::closure, 1, "closed"));
    reference_records.push_back(record(1, EvidenceLane::closure, 1, "unconfirmed"));
    FakeReader native{header(EvidenceOrigin::native), native_records};
    FakeReader reference{header(EvidenceOrigin::reference), reference_records};
    auto const result = compare_evidence(native, reference, fixture());
    demo_test::require(!result.matched && result.compared_records == 4,
                       "unpaired IDs do not shift equal later IDs or count as compared pairs");
    demo_test::require(result.lanes.front().native_records == 1 &&
                           result.lanes.front().reference_records == 24,
                       "counts include the entire lane");
    demo_test::require(result.differences.size() == 4, "bounded details and suppression count");
    demo_test::require_contains(result.differences.at(0),
                                "missing native record incarnation 1 resident #2",
                                "the first absent record is named");
    demo_test::require_contains(result.differences.at(2), "closure #1 differs",
                                "a later lane still reports its byte mismatch");
}

void reader_failures_propagate() {
    FakeReader native{header(EvidenceOrigin::native), sample_native(), true};
    FakeReader reference{header(EvidenceOrigin::reference), sample_native()};
    bool propagated = false;
    try {
        compare_evidence(native, reference, fixture());
    } catch (std::runtime_error const&) {
        propagated = true;
    }
    demo_test::require(
        propagated,
        "an unreadable artifact propagates instead of becoming an empty comparable stream");
}

} // namespace

int main() {
    identical_streams_match();
    payload_bytes_are_compared_exactly();
    causes_are_compared();
    identity_mismatches_are_differences_not_matches();
    different_fixture_selection_is_a_difference();
    an_unpaired_record_is_a_difference();
    early_lane_mismatches_do_not_hide_later_lanes();
    reader_failures_propagate();
    return demo_test::finish();
}
