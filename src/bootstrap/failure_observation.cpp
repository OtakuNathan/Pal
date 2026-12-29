#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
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
        wire_json::put(&out, "model_kind", static_cast<int>(*value.model_kind));
    if (value.submission)
        wire_json::put(&out, "submission", submission(*value.submission));
    if (value.http_status)
        wire_json::put(&out, "http_status", *value.http_status);
    if (value.storage)
        wire_json::put(&out, "storage",
                       {{"code", static_cast<int>(value.storage->code)},
                        {"system", value.storage->system},
                        {"extent", static_cast<int>(value.storage->extent)},
                        {"cleanup", value.storage->cleanup}});
    if (value.checkpoint)
        wire_json::put(&out, "checkpoint", static_cast<int>(*value.checkpoint));
    if (value.history)
        wire_json::put(&out, "history", static_cast<int>(*value.history));
    if (value.cut)
        wire_json::put(&out, "cut", static_cast<int>(*value.cut));
    return out;
}
files::Outcome<Capture> capture(std::string root, std::string bytes) {
    auto identity = files::fresh_identity();
    if (!identity.failure.ok())
        return {identity.failure};
    using Writer = files::OpenWriter;
    auto opened = Writer::open({transfer::move(root),
                                transfer::move(identity).value,
                                {},
                                "complete returned failure reports (credentials redacted)"});
    if (!opened.failure.ok())
        return {opened.failure};
    auto written = Writer::append(transfer::move(opened).value, transfer::move(bytes));
    if (!written.failure.ok())
        return {written.failure};
    return Writer::finish(transfer::move(written).value);
}
// One invocation owns the optional file until it is attached to the
// accepted response or explicitly removed after a failed projection.
class FailureInspection {
    std::optional<Capture> snapshot;
    ObservationPayload project(Window input, std::string root, std::string timestamp) {
        auto reports = std::exchange(input.reports, {});
        Json summaries = Json::array();
        for (auto summary : reports) {
            for (auto key : {"related_ids", "evidence", "documents_checked", "possible_solutions"})
                summary.erase(key);
            // All free text is authored below from bounded constants and numeric codes.
            wire_json::put(&summary, "truncated_fields", Json::array());
            summaries.push_back(transfer::move(summary));
        }
        Json doc{
            {"recent_report_count", input.count},
            {"recent_failure_count", input.degraded},
            {"latest_report_id", reports.empty() ? Json(nullptr) : reports.back()["report_id"]},
            {"history_scope", "resident_recent_reports"},
            {"returned_report_count", reports.size()},
            {"omitted_report_count", input.count - reports.size()},
            {"report_limit", 16},
            {"recent_diagnostics", transfer::move(summaries)},
            {"diagnostics",
             {{"observed_at", transfer::move(timestamp)},
              {"source", "resident"},
              {"partial", false},
              {"unavailable_sections", Json::object()}}}};
        if (reports.empty())
            wire_json::put(&doc, "reports_file",
                           {{"status", "not_needed"}, {"reason", "no_recent_reports"}});
        else {
            auto result =
                capture(transfer::move(root), Json{{"reports", transfer::move(reports)}}.dump(2));
            if (!result.failure.ok()) {
                auto error = result.failure;
                wire_json::put(
                    &doc, "reports_file",
                    {{"status", "unavailable"},
                     {"error",
                      "Snapshot failure stage=" + std::to_string(static_cast<int>(error.stage)) +
                          " code=" + std::to_string(static_cast<int>(error.code)) +
                          " errno=" + std::to_string(error.system_error) +
                          " cleanup=" + std::to_string(error.cleanup_error)}});
                wire_json::put(&doc["diagnostics"], "partial", true);
                wire_json::put(&doc["diagnostics"]["unavailable_sections"], "reports_file",
                               "output_storage_unavailable");
            } else {
                snapshot.emplace(transfer::move(result).value);
                wire_json::put(&doc, "reports_file",
                               {{"file_path", snapshot->path},
                                {"size_bytes", snapshot->size},
                                {"sha256", snapshot->digest},
                                {"read_only", true},
                                {"format", "json"}});
            }
        }
        return doc;
    }

  public:
    ToolCallOutcome run(Window window, std::string root, ToolCallRequest request) {
        auto result = observation_handler(
            "failure", "inspect_failure",
            ff_static::bind_once(
                [this](Window input, std::string directory, std::string stamp) {
                    return project(transfer::move(input), transfer::move(directory),
                                   transfer::move(stamp));
                },
                transfer::move(window), transfer::move(root)))(transfer::move(request));
        if (!snapshot)
            return result;
        if (std::holds_alternative<ToolCallResult>(result))
            return with_snapshot(std::get<ToolCallResult>(transfer::move(result)),
                                 std::exchange(snapshot, {}).value());
        auto directory = std::filesystem::path(snapshot->path).parent_path().string();
        if (!files::remove_snapshot(transfer::move(directory), std::exchange(snapshot, {}).value())
                 .ok())
            return Fault{FaultKind::unavailable, Extent::uncertain,
                         "Failure report snapshot rollback failed"};
        return result;
    }
};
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
        wire_json::put(&evidence, "submission", submission(*value.submission));
    if (value.primary)
        wire_json::put(&evidence, "primary", facts(*value.primary));
    if (value.cleanup)
        wire_json::put(&evidence, "cleanup", facts(*value.cleanup));
    if (value.persistence)
        wire_json::put(&evidence, "persistence", facts(*value.persistence));
    if (value.close_fault)
        wire_json::put(&evidence, "close_fault", static_cast<int>(*value.close_fault));
    auto degraded = value.checkpoint == ClosePoint::degraded && value.history_accepted &&
                    !value.primary && !value.cleanup;
    if (degraded && degraded_ < 32)
        ++degraded_;
    wire_json::put(&evidence, "checkpoint", static_cast<int>(value.checkpoint));
    wire_json::put(&evidence, "memory", static_cast<int>(value.memory));
    Json report{{"report_id", "failure-" + id.value},
                {"subsystem", subsystem},
                {"component", "dialogue"},
                {"severity", "error"},
                {"failure_kind", kind},
                {"why_blocked", "The turn owner reported an unresolved failure."},
                {"current_blocker", transfer::move(blocker)},
                {"impact", value.history_accepted
                               ? "History was accepted but turn settlement failed."
                               : "Turn completion was not confirmed."},
                {"attempted_actions", Json::array()},
                {"documents_checked", Json::array()},
                {"possible_solutions", Json::array({next})},
                {"evidence", transfer::move(evidence)},
                {"safe_to_retry", false},
                {"requires_developer_action", true},
                {"recommended_next_step", next},
                {"related_ids", Json::object()},
                {"verification_status", degraded ? "degraded" : "failed"}};
    reports_.push_back(transfer::move(report));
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
    constexpr auto name = "inspect_failure";
    constexpr auto summary =
        "Inspect failure tracking counts and the last 16 structured failure summaries, with a file containing full report details and evidence.";
    auto prepare =
        NativeToolPreparation{[observe = transfer::move(observe), root = transfer::move(root)](
                                  ToolCallRequest request) -> NativeToolWork {
            auto window = request.arguments.empty() ? observe() : Window{};
            return ff_static::bind_once(
                [](Window input, std::string directory, ToolCallRequest call) {
                    return FailureInspection{}.run(transfer::move(input), transfer::move(directory),
                                                   transfer::move(call));
                },
                transfer::move(window), root, transfer::move(request));
        }};
    NativeToolSpec tool{
        ToolSchedule::serial,
        {name,
         summary,
         {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}}},
        "intro_module_failure_show",
        "failure",
        summary,
        {},
        execution::Mode::indirect,
        transfer::move(prepare)};
    // Domain BM25 indexes normalized purpose and auxiliary words only. Object
    // words remain available for the independent keyword search.
    execution::search::Record rank{
        .alias = name,
        .lower_alias = name,
        .domain = tool.domain,
        .alias_words = {"inspect", "failure"},
        .alias_action = {"inspect"},
        .objects = {"state", "report", "reports", "error", "errors", "history"},
        .vocabulary = {"status", "show", "get", "list", "summary", "recent", "delivery", "blocker",
                       "diagnosis"},
        .purpose = {"16", "containing", "counts", "details", "evidence", "failure", "file", "full",
                    "inspect", "last", "report", "structured", "summaries", "tracking"},
        .primary = {"inspect"},
        .domain_base = {"16",        "blocker",    "containing", "count",   "delivery", "detail",
                        "diagnosis", "evidence",   "failure",    "file",    "full",     "get",
                        "inspect",   "last",       "list",       "recent",  "report",   "show",
                        "status",    "structured", "summary",    "tracking"}};
    rank.vocabulary.insert(rank.vocabulary.end(), rank.objects.begin(), rank.objects.end());
    tool.discovery.emplace(NativeDiscovery{
        "failure",
        "introspection",
        "",
        transfer::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "local_read"},
           {"idempotency", "idempotent"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          "Investigating recent recorded failures, blockers, attempted repairs and verification outcomes. Takes no arguments; returns one fixed recent window, not a complete error history or a health probe."},
         {"do_not_use_when",
          "Checking LLM token or cost metrics (use inspect_llm). Checking proactive task execution history (use list_proactive_runs). Unrecorded transport errors still require the affected service logs."}}});
    return tool;
}
}
