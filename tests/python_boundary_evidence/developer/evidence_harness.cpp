// Focused developer harness for the evidence module.
//
// It compiles the module's own translation units and exercises the two owned
// C++ surfaces against artifacts produced by the Python writer:
//
//   evidence_harness read <dir> <origin> <script> <wire> <digest>
//       stream the artifact, or report the reader diagnostic (exit 3)
//   evidence_harness projection
//       assert the per-Mark resident projection of typed Trace values

#include "evidence_format.hpp"
#include "pal_native/fixture_contract.hpp"
#include "pal_native/resident_trace.hpp"

#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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

int drain(EvidenceReader& reader) {
    auto const header = reader.header();
    std::cout << "header " << (header.origin == EvidenceOrigin::native ? "native" : "reference")
              << ' ' << evidence_v1::script_name(header.selection.script) << ' '
              << evidence_v1::wire_name(header.selection.wire) << ' ' << header.corpus_sha256
              << '\n';
    while (auto const record = reader.next()) {
        std::cout << "record " << record->id.incarnation << ' '
                  << evidence_v1::kLanes[static_cast<std::size_t>(record->id.lane)] << ' '
                  << record->id.ordinal << ' ' << causes_text(record->causes) << ' '
                  << record->payload << '\n';
    }
    std::cout << "eof\n";
    return 0;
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
        return drain(*reader);
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 3;
    }
}

Lease const lease{"turn-a", TurnKind::chat, 2};

template <class Observation>
Trace trace(Observation observation, std::optional<std::uint64_t> round = std::nullopt) {
    return Trace{TraceObservation{observation}, round, "diagnostic prose is never comparable"};
}

int check(std::string_view what, std::string const& actual, std::string const& expected) {
    if (actual == expected) {
        return 0;
    }
    std::cerr << what << ": expected " << expected << " but projected " << actual << '\n';
    return 1;
}

int projection_main() {
    int failures = 0;
    failures += check(
        "reserved",
        project_resident(trace(TraceEvent<Mark::reserved, Lease>{lease, std::monostate{}})),
        R"(["turn-a",2,null,"reserved",null,null,"chat"])");
    failures += check(
        "queued_user",
        project_resident(trace(TraceEvent<Mark::queued_user, std::monostate, std::string>{
            std::monostate{}, "msg-1"})),
        R"([null,null,null,"queued_user",null,null,"msg-1"])");
    failures += check(
        "admission_refused",
        project_resident(trace(
            TraceEvent<Mark::admission_refused, std::monostate, AdmissionDenied>{
                std::monostate{}, AdmissionDenied{TurnKind::background, Admission::barrier}},
            1)),
        R"MULTI([null,null,null,"admission_refused",null,null,["background","barrier"]])MULTI");

    Ticket const ticket{lease, 7};
    TraceEffect const close_ticket{ticket, TraceOp::close_turn};
    failures += check(
        "effect_completed close",
        project_resident(trace(TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>{
                                   close_ticket,
                                   CloseCode{MemoryStatus::pending, ClosePoint::degraded,
                                             FaultKind::closure_pending}},
                               3)),
        R"(["turn-a",2,3,"effect_completed","close_turn",7,["close","pending","degraded","closure_pending"]])");
    failures += check(
        "effect_completed ok",
        project_resident(trace(TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>{
            TraceEffect{ticket, TraceOp::generate}, std::monostate{}})),
        R"(["turn-a",2,null,"effect_completed","generate",7,"ok"])");
    // A presentation update is its own operation, not a terminal reply.
    failures += check(
        "present_update ok",
        project_resident(trace(TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>{
            TraceEffect{ticket, TraceOp::present_update}, std::monostate{}})),
        R"(["turn-a",2,null,"effect_completed","present_update",7,"ok"])");
    failures += check(
        "present_update fault",
        project_resident(trace(TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>{
            TraceEffect{ticket, TraceOp::present_update},
            FailureCode{FaultKind::transport, Extent::uncertain}})),
        R"(["turn-a",2,null,"effect_completed","present_update",7,["fault","transport","uncertain"]])");
    failures += check(
        "safe_point",
        project_resident(trace(TraceEvent<Mark::safe_point, TraceEffect, Merged>{
            TraceEffect{ticket, TraceOp::interject}, Merged{4}})),
        R"(["turn-a",2,null,"safe_point","interject",7,4])");
    failures += check(
        "effect_rejected",
        project_resident(trace(TraceEvent<Mark::effect_rejected, TraceEffect, Enqueue>{
            TraceEffect{ticket, TraceOp::open}, Enqueue::full})),
        R"(["turn-a",2,null,"effect_rejected","open",7,"full"])");
    failures += check(
        "result_recorded",
        project_resident(trace(TraceEvent<Mark::result_recorded, TraceEffect, RecordedResult>{
            TraceEffect{ticket, TraceOp::invoke}, RecordedResult{CallId{"call-1"}, false}})),
        R"(["turn-a",2,null,"result_recorded","invoke",7,["call-1",false]])");
    failures += check(
        "failure keeps the ticket",
        project_resident(trace(TraceEvent<Mark::failure, TraceIdentity, FailureCode>{
            TraceIdentity{close_ticket}, FailureCode{FaultKind::revoked, Extent::not_applied}})),
        R"(["turn-a",2,null,"failure","close_turn",7,["revoked","not_applied"]])");
    failures += check(
        "stale keeps the presented identity",
        project_resident(trace(TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>{
            TraceIdentity{TraceEffect{ticket, TraceOp::invoke}},
            RejectedReduction{Reduction::task_finished, TraceIdentity{Lease{"turn-b",
                                                                           TurnKind::background, 4}},
                              ObservedPhase::idle}})),
        R"(["turn-a",2,null,"stale","invoke",7,["task_finished",["turn-a","chat",2,"invoke",7],["turn-b","background",4],"idle"]])");
    failures += check(
        "local_reply_accepted",
        project_resident(trace(TraceEvent<Mark::local_reply_accepted, TraceEffect, OutboxAccepted>{
            TraceEffect{ticket, TraceOp::reply}, OutboxAccepted{"reply-1"}})),
        R"(["turn-a",2,null,"local_reply_accepted","reply",7,"reply-1"])");
    failures += check(
        "cleanup_pending",
        project_resident(trace(TraceEvent<Mark::cleanup_pending, TraceEffect, CloseCode>{
            TraceEffect{ticket, TraceOp::close_turn},
            CloseCode{MemoryStatus::unconfirmed, ClosePoint::unconfirmed, std::nullopt}})),
        R"(["turn-a",2,null,"cleanup_pending","close_turn",7,["unconfirmed","unconfirmed",null]])");
    failures += check(
        "program_finished",
        project_resident(trace(TraceEvent<Mark::program_finished, Lease, ExitKind>{
            lease, ExitKind::interrupted})),
        R"(["turn-a",2,null,"program_finished",null,null,"interrupted"])");
    failures += check(
        "point_saved",
        project_resident(trace(TraceEvent<Mark::point_saved, TraceEffect, std::monostate>{
            TraceEffect{ticket, TraceOp::seal_round}, std::monostate{}})),
        R"(["turn-a",2,null,"point_saved","seal_round",7,"saved"])");
    failures += check(
        "batch_accepted",
        project_resident(trace(TraceEvent<Mark::batch_accepted, TraceEffect, std::monostate>{
            TraceEffect{ticket, TraceOp::accept}, std::monostate{}})),
        R"(["turn-a",2,null,"batch_accepted","accept",7,null])");

    if (failures == 0) {
        std::cout << "projection ok\n";
    }
    return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string_view(argv[1]) == "projection") {
        return projection_main();
    }
    if (argc == 7 && std::string_view(argv[1]) == "read") {
        return read_main(argv + 2);
    }
    std::cerr << "usage: evidence_harness read <dir> <origin> <script> <wire> <digest>\n"
                 "       evidence_harness projection\n";
    return 2;
}
