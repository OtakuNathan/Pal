#include "failure_observation.hpp"
#include "observation_tool.hpp"
#include "tool_snapshot.hpp"
#include "../execution/snapshot_file_io.hpp"

namespace pal::native_v1::bootstrap::failure_observation {
namespace {
using ir::Json;
namespace files = execution::snapshots::files;
using Capture = execution::snapshots::Ref;
std::string submission(model::Extent extent) {
    if (extent == model::Extent::not_submitted)
        return "not_submitted";
    if (extent == model::Extent::submitted)
        return "submitted";
    return "unknown";
}
// Diagnostic strings can contain provider bodies. Project only typed evidence.
Json facts(TurnFaultFacts value) {
    Json out{{"domain", static_cast<int>(value.domain)}, {"kind", static_cast<int>(value.kind)}};
    if (value.model_kind)
        out["model_kind"] = static_cast<int>(*value.model_kind);
    if (value.submission)
        out["submission"] = submission(*value.submission);
    if (value.http_status)
        out["http_status"] = *value.http_status;
    if (value.storage)
        out["storage"] = {{"code", static_cast<int>(value.storage->code)},
                          {"system", value.storage->system},
                          {"extent", static_cast<int>(value.storage->extent)},
                          {"cleanup", value.storage->cleanup}};
    if (value.checkpoint)
        out["checkpoint"] = static_cast<int>(*value.checkpoint);
    if (value.history)
        out["history"] = static_cast<int>(*value.history);
    if (value.cut)
        out["cut"] = static_cast<int>(*value.cut);
    return out;
}
files::Outcome<Capture> capture(std::string root, std::string bytes) {
    auto identity = files::fresh_identity();
    if (!identity.failure.ok())
        return {identity.failure};
    using Writer = files::OpenWriter;
    auto opened = Writer::open({std::move(root),
                                std::move(identity.value),
                                {},
                                "complete returned failure reports (credentials redacted)"});
    if (!opened.failure.ok())
        return {opened.failure};
    auto written = Writer::append(std::move(opened.value), std::move(bytes));
    if (!written.failure.ok())
        return {written.failure};
    return Writer::finish(std::move(written.value));
}
ToolCallOutcome inspect(Window window, std::string root, ToolCallRequest request) {
    std::optional<Capture> snapshot;
    auto handler = observation_handler(
        "failure", "inspect_failure", [&](std::string timestamp) -> ObservationPayload {
            auto& reports = window.reports;
            Json summaries = Json::array();
            for (auto summary : reports) {
                for (auto key :
                     {"related_ids", "evidence", "documents_checked", "possible_solutions"})
                    summary.erase(key);
                // All free text is authored below from bounded constants and numeric codes.
                summary["truncated_fields"] = Json::array();
                summaries.push_back(std::move(summary));
            }
            Json doc{
                {"recent_report_count", window.count},
                {"recent_failure_count", window.degraded},
                {"latest_report_id", reports.empty() ? Json(nullptr) : reports.back()["report_id"]},
                {"history_scope", "resident_recent_reports"},
                {"returned_report_count", reports.size()},
                {"omitted_report_count", window.count - reports.size()},
                {"report_limit", 16},
                {"recent_diagnostics", std::move(summaries)},
                {"diagnostics",
                 {{"observed_at", std::move(timestamp)},
                  {"source", "resident"},
                  {"partial", false},
                  {"unavailable_sections", Json::object()}}}};
            if (reports.empty())
                doc["reports_file"] = {{"status", "not_needed"}, {"reason", "no_recent_reports"}};
            else {
                auto result =
                    capture(std::move(root), Json{{"reports", std::move(reports)}}.dump(2));
                if (!result.failure.ok()) {
                    auto error = result.failure;
                    doc["reports_file"] = {
                        {"status", "unavailable"},
                        {"error",
                         "Snapshot failure stage=" + std::to_string(static_cast<int>(error.stage)) +
                             " code=" + std::to_string(static_cast<int>(error.code)) +
                             " errno=" + std::to_string(error.system_error) +
                             " cleanup=" + std::to_string(error.cleanup_error)}};
                    doc["diagnostics"]["partial"] = true;
                    doc["diagnostics"]["unavailable_sections"]["reports_file"] =
                        "output_storage_unavailable";
                } else {
                    snapshot.emplace(std::move(result.value));
                    doc["reports_file"] = {{"file_path", snapshot->path},
                                           {"size_bytes", snapshot->size},
                                           {"sha256", snapshot->digest},
                                           {"read_only", true},
                                           {"format", "json"}};
                }
            }
            return doc;
        });
    auto result = handler(request);
    if (!snapshot)
        return result;
    if (auto* response = std::get_if<ToolCallResult>(&result))
        return with_snapshot(std::move(*response), std::move(*snapshot));
    auto directory = std::filesystem::path(snapshot->path).parent_path().string();
    if (!files::remove_snapshot(std::move(directory), std::move(*snapshot)).ok())
        return Fault{FaultKind::unavailable, Extent::uncertain,
                     "Failure report snapshot rollback failed"};
    return result;
}
}
bool Owner::record(TurnFailureEvidence value) {
    auto id = files::fresh_identity();
    if (!id.failure.ok())
        return false;
    auto domain = value.primary       ? value.primary->domain
                  : value.persistence ? DialogueCode::storage
                  : value.cleanup     ? value.cleanup->domain
                                      : DialogueCode::invariant;
    bool model = domain == DialogueCode::model || domain == DialogueCode::unsupported_response;
    bool memory = domain == DialogueCode::storage || domain == DialogueCode::history;
    auto subsystem = model ? "llm" : memory ? "memory" : "core";
    auto kind = model ? "model_request_failed" : memory ? "history_commit_failed" : "turn_failed";
    std::string blocker = model    ? "LLM invocation failed."
                          : memory ? "History operation failed."
                                   : "Turn did not settle successfully.";
    if (value.primary && value.primary->http_status)
        blocker += " HTTP " + std::to_string(*value.primary->http_status) + ".";
    auto next = model    ? "Inspect the endpoint and submission evidence before any retry."
                : memory ? "Inspect the checkpoint and archive receipts before retrying."
                         : "Inspect the turn and cleanup receipts.";
    Json evidence{{"history_accepted", value.history_accepted}};
    if (value.submission)
        evidence["submission"] = submission(*value.submission);
    if (value.primary)
        evidence["primary"] = facts(std::move(*value.primary));
    if (value.cleanup)
        evidence["cleanup"] = facts(std::move(*value.cleanup));
    if (value.persistence)
        evidence["persistence"] = facts(std::move(*value.persistence));
    if (value.close_fault)
        evidence["close_fault"] = static_cast<int>(*value.close_fault);
    auto degraded = value.checkpoint == ClosePoint::degraded && value.history_accepted &&
                    !value.primary && !value.cleanup;
    if (degraded && degraded_ < 32)
        ++degraded_;
    evidence["checkpoint"] = static_cast<int>(value.checkpoint);
    evidence["memory"] = static_cast<int>(value.memory);
    Json report{{"report_id", "failure-" + id.value},
                {"subsystem", subsystem},
                {"component", "dialogue"},
                {"severity", "error"},
                {"failure_kind", kind},
                {"why_blocked", "The turn owner reported an unresolved failure."},
                {"current_blocker", std::move(blocker)},
                {"impact", value.history_accepted
                               ? "History was accepted but turn settlement failed."
                               : "Turn completion was not confirmed."},
                {"attempted_actions", Json::array()},
                {"documents_checked", Json::array()},
                {"possible_solutions", Json::array({next})},
                {"evidence", std::move(evidence)},
                {"safe_to_retry", false},
                {"requires_developer_action", true},
                {"recommended_next_step", next},
                {"related_ids", Json::object()},
                {"verification_status", degraded ? "degraded" : "failed"}};
    reports_.push_back(std::move(report));
    if (reports_.size() > 32)
        reports_.pop_front();
    return true;
}
Window Owner::recent() const {
    Window result{reports_.size(), degraded_};
    for (size_t i = reports_.size() > 16 ? reports_.size() - 16 : 0; i < reports_.size(); ++i)
        result.reports.push_back(reports_[i]);
    return result;
}

NativeToolSpec declaration(std::function<Window()> observe, std::string root) {
    NativeToolSpec tool;
    tool.definition.name = "inspect_failure";
    tool.definition.input_schema = {
        {"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}};
    tool.canonical = "intro_module_failure_show";
    tool.domain = "failure";
    tool.definition.description = tool.summary =
        "Inspect failure tracking counts and the last 16 structured failure summaries, with a file containing full report details and evidence.";
    tool.mode = execution::Mode::indirect;
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"inspect", "failure"};
    rank.alias_action = rank.primary = {"inspect"};
    rank.objects = {"state", "report", "reports", "error", "errors", "history"};
    rank.vocabulary = {"status", "show",     "get",     "list",     "summary",
                       "recent", "delivery", "blocker", "diagnosis"};
    rank.vocabulary.insert(rank.vocabulary.end(), rank.objects.begin(), rank.objects.end());
    rank.purpose = {"16",      "containing", "counts",    "details", "evidence",
                    "failure", "file",       "full",      "inspect", "last",
                    "report",  "structured", "summaries", "tracking"};
    // Domain BM25 indexes normalized purpose and auxiliary words only. Object
    // words remain available for the independent keyword search.
    rank.domain_base = {"16",        "blocker",    "containing", "count",   "delivery", "detail",
                        "diagnosis", "evidence",   "failure",    "file",    "full",     "get",
                        "inspect",   "last",       "list",       "recent",  "report",   "show",
                        "status",    "structured", "summary",    "tracking"};
    tool.discovery = NativeDiscovery{
        "failure",
        "introspection",
        "",
        std::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "local_read"},
           {"idempotency", "idempotent"},
           {"lifecycle_access", "shared"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          "Investigating recent recorded failures, blockers, attempted repairs and verification outcomes. Takes no arguments; returns one fixed recent window, not a complete error history or a health probe."},
         {"do_not_use_when",
          "Checking LLM token or cost metrics (use inspect_llm). Checking proactive task execution history (use list_proactive_runs). Unrecorded transport errors still require the affected service logs."}}};
    tool.handler = NativeToolPreparation{[observe = std::move(observe), root = std::move(root)](
                                             ToolCallRequest request) -> NativeToolWork {
        auto window = request.arguments.empty() ? observe() : Window{};
        return [window = std::move(window), root, request = std::move(request)]() mutable {
            return inspect(std::move(window), std::move(root), std::move(request));
        };
    }};
    return tool;
}
}
