#include "dialogue_presentation.hpp"
#include "fault_text.hpp"
#include "../../../src/history/compact_checkpoint.hpp"
#include "../../../src/history/table_outcome.hpp"
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <source_location>
#include <string>
#include <unistd.h>
#include <vector>

namespace b = pal::native_v1::bootstrap;
namespace p = pal::native_v1::bootstrap::presentation;
namespace c = pal::native_v1::channel;
namespace m = pal::native_v1::model;
using Json = p::Json;

void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::fprintf(stderr, "fault presentation test failed at line %u\n", where.line());
        std::abort();
    }
}

c::PresentationFailure failure_of(std::vector<p::DisplayEvent> events) {
    auto frames = p::human_frames(std::move(events), p::DisplayResult::failed, {});
    for (auto& frame : frames)
        if (auto* failure = std::get_if<c::PresentationFailure>(&frame))
            return *failure;
    check(false);
    return {};
}

template <typename Body> std::string capture_stderr(Body&& body) {
    std::fflush(stderr);
    auto capture = std::tmpfile();
    check(capture != nullptr);
    auto saved = ::dup(fileno(stderr));
    check(saved >= 0);
    check(::dup2(fileno(capture), fileno(stderr)) >= 0);
    body();
    std::fflush(stderr);
    ::dup2(saved, fileno(stderr));
    ::close(saved);
    std::rewind(capture);
    std::string result;
    char buffer[4096];
    while (auto read = std::fread(buffer, 1, sizeof(buffer), capture))
        result.append(buffer, read);
    std::fclose(capture);
    return result;
}

std::string human_of(const c::HumanFrame& frame) {
    if (auto* text = std::get_if<c::ControlText>(&frame))
        return text->human;
    if (auto* delta = std::get_if<c::TextDelta>(&frame))
        return delta->text;
    return {};
}

int main() {
    for (int code = 0; code <= static_cast<int>(b::DialogueCode::usage); ++code)
        check(p::code_text(p::dialogue_code_text, code).size() > 20);
    for (int code = 0;
         code <= static_cast<int>(pal::native_v1::history::TableCode::already_compacted); ++code)
        check(p::code_text(p::table_code_text, code).size() > 20);
    for (int code = 0; code <= static_cast<int>(pal::native_v1::history::checkpoint::Code::capture);
         ++code)
        check(p::code_text(p::checkpoint_code_text, code).size() > 20);
    for (int code = 0; code <= static_cast<int>(m::FailureKind::protocol); ++code)
        check(p::code_text(p::model_failure_kind_text, code).size() > 20);
    for (int code = 0; code <= static_cast<int>(m::Extent::submitted); ++code)
        check(p::code_text(p::model_extent_text, code).size() > 20);

    // The exact compact failure shape reported by the native resident: the model
    // summary failed validation and no dialogue fault was recorded.
    Json compact_candidate{{"event", "compact_failed"},
                           {"checkpoint", nullptr},
                           {"installed", false},
                           {"extent", 2},
                           {"ready", true},
                           {"failure", nullptr},
                           {"cleanup", nullptr},
                           {"candidate_code", 1},
                           {"candidate_diagnostic", "checkpoint missing fields: continuity"}};
    auto candidate = failure_of({{p::DisplayKind::failure, compact_candidate}});
    check(candidate.human.find("Context compaction did not complete") != std::string::npos);
    check(candidate.human.find("did not pass validation") != std::string::npos);
    check(candidate.human.find("diagnostic log") != std::string::npos);
    check(candidate.human.find("candidate_code") == std::string::npos &&
          candidate.human.find('{') == std::string::npos);
    check(candidate.diagnostic.find("\"candidate_code\":1") != std::string::npos);
    check(candidate.diagnostic.find("checkpoint missing fields: continuity") != std::string::npos);

    Json compact_history{{"event", "compact_failed"},
                         {"installed", false},
                         {"extent", 0},
                         {"ready", true},
                         {"failure", {{"code", 8}, {"history_code", 11}}},
                         {"cleanup", nullptr}};
    auto history = failure_of({{p::DisplayKind::failure, compact_history}});
    check(history.human.find("Context compaction did not complete") != std::string::npos);
    check(history.human.find("conversation history cannot be used") != std::string::npos);
    check(history.human.find("history_code") == std::string::npos);
    namespace h = pal::native_v1::history;
    auto fault =
        b::DialogueFault{b::DialogueCode::history, h::TableOutcome{h::TableCode::already_compacted,
                                                                   "summary text may change"}};
    auto summary = p::fault_json(&fault);
    auto exhausted =
        failure_of({{p::DisplayKind::failure,
                     {{"event", "turn_failed"}, {"failure", summary}, {"extent", 0}}}});
    check(exhausted.human.find("context budget") != std::string::npos &&
          exhausted.human.find("no longer exists") == std::string::npos);
    check(exhausted.diagnostic.find("summary_only") != std::string::npos);
    auto manual = failure_of(
        {{p::DisplayKind::failure, {{"event", "compact_failed"}, {"failure", summary}}}});
    check(manual.human.find("already a summary") != std::string::npos &&
          manual.human.find("active turn") == std::string::npos);

    Json turn{{"event", "turn_failed"},
              {"extent", 2},
              {"cancelled", false},
              {"history_accepted", false},
              {"failure", {{"code", 6}, {"model_kind", 4}, {"model_extent", 2}}},
              {"cleanup", nullptr},
              {"persistence", nullptr},
              {"accounting_code", nullptr},
              {"checkpoint", 2}};
    auto transport = failure_of({{p::DisplayKind::failure, turn}});
    check(transport.human.find("The connection to the model provider failed.") !=
          std::string::npos);
    check(transport.human.find("The request was submitted. Any partial reply is incomplete.") !=
          std::string::npos);

    Json provider{
        {"event", "turn_failed"},
        {"extent", 0},
        {"cancelled", false},
        {"history_accepted", false},
        {"failure", {{"code", 6}, {"model_kind", 5}, {"model_extent", 0}, {"http_status", 400u}}},
        {"cleanup", nullptr},
        {"persistence", nullptr},
        {"accounting_code", nullptr},
        {"checkpoint", 2}};
    auto http = failure_of({{p::DisplayKind::failure, provider}});
    check(http.human.find("The model provider reported an error (HTTP 400).") != std::string::npos);
    check(http.human.find("The request was not submitted.") != std::string::npos);

    Json refused{{"event", "refused"},
                 {"reason", "no_active_model"},
                 {"message", "No active model. Select one with /model."}};
    auto refusal = failure_of({{p::DisplayKind::failure, refused}});
    check(refusal.human == "No active model. Select one with /model.");

    Json compact_refused{{"event", "compact_refused"},
                         {"fault", {{"code", 8}, {"history_code", 11}}}};
    auto refused_compact = failure_of({{p::DisplayKind::failure, compact_refused}});
    check(refused_compact.human.find("Pal cannot compact the conversation right now.") !=
          std::string::npos);
    check(refused_compact.human.find("conversation history cannot be used") != std::string::npos);

    Json handoff_candidate{{"event", "handoff_failed"},
                           {"ready", true},
                           {"compact_checkpoint", nullptr},
                           {"failure", nullptr},
                           {"compact_installed", false},
                           {"compact_extent", 2},
                           {"compact_failure", nullptr},
                           {"compact_cleanup", nullptr},
                           {"candidate_code", 1},
                           {"candidate_diagnostic", "checkpoint missing fields: summary"}};
    auto handoff = failure_of({{p::DisplayKind::failure, handoff_candidate}});
    check(handoff.human.find("Pal could not switch to the requested model.") != std::string::npos);
    check(handoff.human.find("did not pass validation") != std::string::npos);

    // Overlong / surrogate bytes in candidate_diagnostic must be sanitized to valid UTF-8.
    b::DialogueCompactReport bad_utf8;
    bad_utf8.run = "utf8-check";
    bad_utf8.ready = true;
    bad_utf8.extent = m::Extent::submitted;
    bad_utf8.candidate_failure =
        b::CompactCandidateFailure{pal::native_v1::history::checkpoint::Code::validation,
                                   std::string("bad:\xc0\x80\xed\xa0\x80ok", 11)};
    std::vector<p::DisplayEvent> emitted;
    check(p::present(
              [&](p::DisplayKind kind, Json body) {
                  emitted.push_back({kind, std::move(body)});
                  return true;
              },
              bad_utf8) == p::DisplayResult::more);
    check(emitted.size() == 1 && emitted.front().kind == p::DisplayKind::failure);
    auto sanitized = emitted.front().body.at("candidate_diagnostic").get<std::string>();
    check(pal::native_v1::ir::valid_utf8(sanitized) && sanitized.find("bad:") == 0 &&
          sanitized.ends_with("ok") && sanitized.find('?') != std::string::npos);

    Json unknown_failure{{"event", "mystery_failed"}, {"some_code", 999}};
    auto unknown = failure_of({{p::DisplayKind::failure, unknown_failure}});
    check(unknown.human.find("Pal could not complete this request.") != std::string::npos);
    check(unknown.diagnostic.find("mystery_failed") != std::string::npos);

    // Owner-authored human text takes precedence for plugin-owned events.
    Json plugin_failure{{"event", "plugin_failed"},
                        {"human", "The plugin could not reach its storage. Check its settings."}};
    auto plugin = failure_of({{p::DisplayKind::failure, plugin_failure}});
    check(plugin.human == "The plugin could not reach its storage. Check its settings.");

    auto control =
        p::human_frames({{p::DisplayKind::control,
                          Json{{"event", "plugin_note"}, {"human", "Plugin note for the user."}}}},
                        p::DisplayResult::more, {});
    check(control.size() == 2 && human_of(control.front()) == "Plugin note for the user.");

    for (auto invalid : {Json::object(), Json{{"text", 2}}, Json(nullptr)}) {
        auto frames =
            p::human_frames({{p::DisplayKind::reply, invalid}}, p::DisplayResult::more, {});
        check(frames.size() == 1);
        auto* rejected = std::get_if<c::PresentationFailure>(&frames.front());
        check(rejected &&
              rejected->diagnostic.find("presentation_missing_text") != std::string::npos);
    }

    auto unknown_control = p::human_frames(
        {{p::DisplayKind::control, Json{{"event", "mystery_control"}, {"value", 7}}}},
        p::DisplayResult::more, {});
    check(unknown_control.size() == 2 && !human_of(unknown_control.front()).empty());
    check(human_of(unknown_control.front()).find('{') == std::string::npos);

    auto diagnostic_only = p::human_frames(
        {{p::DisplayKind::control,
          Json{{"event", "prompt_log_failed"}, {"diagnostic_only", true}, {"diagnostic_code", 3}}}},
        p::DisplayResult::more, {});
    check(diagnostic_only.size() == 1 &&
          std::holds_alternative<c::Completed>(diagnostic_only.front()));

    auto multi = failure_of(
        {{p::DisplayKind::failure, compact_candidate}, {p::DisplayKind::failure, unknown_failure}});
    check(multi.human.find("More than one problem was reported.") != std::string::npos);

    Json compacted{{"event", "compacted"},
                   {"checkpoint", 3},
                   {"installed", true},
                   {"extent", 2},
                   {"ready", true}};
    auto logged = capture_stderr([&] {
        auto frames = p::human_frames(
            {{p::DisplayKind::failure, compact_candidate}, {p::DisplayKind::control, compacted}},
            p::DisplayResult::failed, {});
        check(frames.size() == 2 && human_of(frames.front()) == "Context compacted.");
    });
    check(logged.find("pal-diag {\"event\":\"compact_failed\"") != std::string::npos);
    check(logged.find("\"candidate_code\":1") != std::string::npos);
    check(logged.find("\"event\":\"compacted\"") != std::string::npos);

    auto quiet = capture_stderr([&] {
        auto frames = p::human_frames(
            {{p::DisplayKind::control,
              Json{{"event", "models"}, {"entries", Json::array()}, {"selected", ""}}}},
            p::DisplayResult::more, {});
        check(frames.size() == 2);
    });
    check(quiet.empty());
    return 0;
}
