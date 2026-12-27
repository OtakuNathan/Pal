// Verifier-owned probe for the comparable-evidence v1 module.
//
// It links the module's own translation units and drives only the two public
// C++ surfaces declared in pal_native/fixture_contract.hpp:
//
//   evidence_probe read <dir> <origin> <script> <wire> <digest>
//       open one reader, dump header/records/EOF, or the diagnostic (exit 3)
//   evidence_probe projection
//       print one `<mark>\t<projected JSON>` line per v1 Mark, so the Python
//       writer can be driven with exactly what project_resident emits
//
// The developer corpus is not reused: this harness keeps the verifier checks
// independent of the producer's own expectations.

#include "evidence_format.hpp"
#include "pal_native/fixture_contract.hpp"
#include "pal_native/resident_trace.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace pal::native_v1;

std::string causes_text(std::vector<EvidenceId> const& causes) {
    if (causes.empty()) {
        return "-";
    }
    std::string out;
    for (auto const& cause : causes) {
        if (!out.empty()) {
            out.push_back(',');
        }
        out += std::to_string(cause.incarnation) + ":" +
               std::string(evidence_v1::kLanes[static_cast<std::size_t>(cause.lane)]) + ":" +
               std::to_string(cause.ordinal);
    }
    return out;
}

int read_main(char const* const* argument) {
    auto const script = evidence_v1::parse_script(argument[2]);
    auto const wire = evidence_v1::parse_wire(argument[3]);
    if (!script.has_value() || !wire.has_value()) {
        std::cerr << "unknown selection\n";
        return 2;
    }
    FixtureCorpus corpus{};
    corpus.selection = ReplayInput{*script, *wire};
    corpus.sha256 = argument[4];
    auto const expected = std::string_view(argument[1]) == "native" ? EvidenceOrigin::native
                                                                   : EvidenceOrigin::reference;
    try {
        auto reader = read_evidence(argument[0], corpus, expected);
        auto const header = reader->header();
        std::cout << "header " << (header.origin == EvidenceOrigin::native ? "native" : "reference")
                  << ' ' << evidence_v1::script_name(header.selection.script) << ' '
                  << evidence_v1::wire_name(header.selection.wire) << ' ' << header.corpus_sha256
                  << '\n';
        while (auto const record = reader->next()) {
            std::cout << "record " << record->id.incarnation << ' '
                      << evidence_v1::kLanes[static_cast<std::size_t>(record->id.lane)] << ' '
                      << record->id.ordinal << ' ' << causes_text(record->causes) << ' '
                      << record->payload << '\n';
        }
        std::cout << "eof\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 3;
    }
}

Lease const kLease{"turn-a", TurnKind::chat, 2};

template <class Observation>
Trace traced(Observation observation, std::optional<std::uint64_t> round = std::nullopt) {
    return Trace{TraceObservation{observation}, round, "diagnostic prose is never comparable"};
}

int projection_main() {
    Ticket const ticket{kLease, 7};
    auto effect = [&ticket](TraceOp op) { return TraceEffect{ticket, op}; };
    auto emit = [](std::string_view mark, std::string const& projected) {
        std::cout << mark << '\t' << projected << '\n';
    };

    emit("queued_user",
         project_resident(traced(
             TraceEvent<Mark::queued_user, std::monostate, std::string>{std::monostate{}, "msg-9"})));
    emit("reserved",
         project_resident(traced(TraceEvent<Mark::reserved, Lease>{kLease, std::monostate{}})));
    emit("admission_refused",
         project_resident(traced(
             TraceEvent<Mark::admission_refused, std::monostate, AdmissionDenied>{
                 std::monostate{},
                 AdmissionDenied{TurnKind::background, Admission::user_priority}},
             3)));
    emit("safe_point",
         project_resident(traced(
             TraceEvent<Mark::safe_point, TraceEffect, Merged>{effect(TraceOp::interject), Merged{4}},
             1)));
    emit("effect_submitted",
         project_resident(traced(TraceEvent<Mark::effect_submitted, TraceEffect>{
             effect(TraceOp::open), std::monostate{}})));
    emit("effect_rejected",
         project_resident(traced(TraceEvent<Mark::effect_rejected, TraceEffect, Enqueue>{
             effect(TraceOp::open), Enqueue::full})));
    emit("effect_completed_ok",
         project_resident(traced(TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>{
             effect(TraceOp::generate), std::monostate{}})));
    emit("effect_completed_fault",
         project_resident(traced(TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>{
             effect(TraceOp::generate), FailureCode{FaultKind::transport, Extent::uncertain}})));
    emit("effect_completed_close",
         project_resident(traced(TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>{
             effect(TraceOp::close_turn),
             CloseCode{MemoryStatus::pending, ClosePoint::degraded, FaultKind::closure_pending}})));
    emit("batch_accepted",
         project_resident(traced(TraceEvent<Mark::batch_accepted, TraceEffect>{
             effect(TraceOp::accept), std::monostate{}})));
    emit("result_recorded",
         project_resident(traced(TraceEvent<Mark::result_recorded, TraceEffect, RecordedResult>{
             effect(TraceOp::invoke), RecordedResult{CallId{"call-1"}, false}})));
    emit("stop_latched",
         project_resident(traced(TraceEvent<Mark::stop_latched, Lease>{kLease, std::monostate{}})));
    emit("local_reply_accepted",
         project_resident(traced(TraceEvent<Mark::local_reply_accepted, TraceEffect, OutboxAccepted>{
             effect(TraceOp::reply), OutboxAccepted{"reply-9f2"}})));
    emit("point_saved",
         project_resident(traced(TraceEvent<Mark::point_saved, TraceEffect>{
             effect(TraceOp::seal_round), std::monostate{}})));
    emit("point_degraded",
         project_resident(traced(TraceEvent<Mark::point_degraded, TraceEffect>{
             effect(TraceOp::seal_round), std::monostate{}})));
    emit("program_finished",
         project_resident(traced(
             TraceEvent<Mark::program_finished, Lease, ExitKind>{kLease, ExitKind::aborted})));
    emit("cleanup_pending",
         project_resident(traced(TraceEvent<Mark::cleanup_pending, TraceEffect, CloseCode>{
             effect(TraceOp::close_turn),
             CloseCode{MemoryStatus::unconfirmed, ClosePoint::unconfirmed, std::nullopt}})));
    emit("stale",
         project_resident(traced(TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>{
             TraceIdentity{effect(TraceOp::invoke)},
             RejectedReduction{Reduction::task_finished,
                               TraceIdentity{Lease{"turn-b", TurnKind::background, 4}},
                               ObservedPhase::idle}})));
    emit("illegal",
         project_resident(traced(TraceEvent<Mark::illegal, TraceIdentity, RejectedReduction>{
             TraceIdentity{std::monostate{}},
             RejectedReduction{Reduction::admit, TraceIdentity{std::monostate{}},
                               ObservedPhase::running}})));
    emit("released",
         project_resident(traced(TraceEvent<Mark::released, Lease>{kLease, std::monostate{}})));
    emit("failure",
         project_resident(traced(TraceEvent<Mark::failure, TraceIdentity, FailureCode>{
             TraceIdentity{std::monostate{}},
             FailureCode{FaultKind::unavailable, Extent::not_applied}})));
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string_view(argv[1]) == "projection") {
        return projection_main();
    }
    if (argc == 7 && std::string_view(argv[1]) == "read") {
        return read_main(argv + 2);
    }
    std::cerr << "usage: evidence_probe read <dir> <origin> <script> <wire> <digest>\n"
                 "       evidence_probe projection\n";
    return 2;
}
