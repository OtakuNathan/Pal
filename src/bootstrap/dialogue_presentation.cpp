#include "../include/pal_native/drain.hpp"
#include "pal_native/read_range.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "dialogue_presentation.hpp"
#include "fault_text.hpp"
#include "memory_inspection_presentation.hpp"
#include "../identity/snapshot_json.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <string_view>
#include <sqlite3.h>

namespace pal::native_v1::bootstrap::presentation {
namespace m = model;
namespace p = persistence;
static_assert(contiguous_codes(dialogue_code_text) && nonempty_text(dialogue_code_text) &&
                  dialogue_code_text.size() == static_cast<std::size_t>(DialogueCode::usage) + 1 &&
                  dialogue_code_text.back().code == static_cast<int>(DialogueCode::usage),
              "every DialogueCode needs one human sentence");
static_assert(contiguous_codes(table_code_text) && nonempty_text(table_code_text) &&
                  table_code_text.size() == 14 &&
                  table_code_text.back().code ==
                      static_cast<int>(history::TableCode::already_compacted),
              "every history TableCode needs one human sentence");
static_assert(contiguous_codes(checkpoint_code_text) && nonempty_text(checkpoint_code_text) &&
                  checkpoint_code_text.size() == 3 &&
                  checkpoint_code_text.back().code ==
                      static_cast<int>(history::checkpoint::Code::capture),
              "every checkpoint Code needs one human sentence");
static_assert(contiguous_codes(model_failure_kind_text) && nonempty_text(model_failure_kind_text) &&
                  model_failure_kind_text.size() == 7 &&
                  model_failure_kind_text.back().code == static_cast<int>(m::FailureKind::protocol),
              "every model FailureKind needs one human sentence");
static_assert(contiguous_codes(model_extent_text) && nonempty_text(model_extent_text) &&
                  model_extent_text.size() == 3 &&
                  model_extent_text.back().code == static_cast<int>(m::Extent::submitted),
              "every model Extent needs one human sentence");
namespace {
// Diagnostic strings can carry model-authored field names. Keep the published
// diagnostic bounded and valid UTF-8 before it enters a human event or a log.
std::string bounded_diagnostic(std::string_view raw, std::size_t limit) {
    std::string result;
    result.reserve(std::min(raw.size(), limit));
    for (std::size_t i = 0; i < raw.size() && result.size() < limit;) {
        auto byte = static_cast<unsigned char>(raw[i]);
        std::size_t length = byte < 0x80           ? 1
                             : (byte >> 5) == 0x6  ? 2
                             : (byte >> 4) == 0xe  ? 3
                             : (byte >> 3) == 0x1e ? 4
                                                   : 0;
        if (!length || i + length > raw.size() || !ir::valid_utf8(raw.substr(i, length))) {
            result += '?';
            ++i;
            continue;
        }
        if (result.size() + length > limit)
            break;
        result.append(raw.substr(i, length));
        i += length;
    }
    return result;
}
}
Json cleanup_json(p::snapshot_retirement::Settlement const* receipt) {
    Json result{{"requested", receipt->requested},
                {"confirmed", receipt->confirmed},
                {"code", static_cast<int>(receipt->journal.failure.code)},
                {"extent", static_cast<int>(receipt->journal.failure.extent)},
                {"system", receipt->journal.failure.system},
                {"storage_cleanup", receipt->journal.failure.cleanup},
                {"changed", receipt->journal.changed},
                {"sequence", receipt->journal.sequence}};
    if (receipt->physical_failure) {
        auto const* physical = &*receipt->physical_failure;
        wire_json::put(&result, "physical_code", static_cast<int>(physical->code));
        wire_json::put(&result, "physical_stage", static_cast<int>(physical->stage));
        wire_json::put(&result, "physical_system", physical->system_error);
        wire_json::put(&result, "physical_cleanup", physical->cleanup_error);
    }
    return result;
}
Json fault_json(DialogueFault const* fault) {
    if (!fault)
        return nullptr;
    Json result = {{"code", static_cast<int>(fault->code)}};
    if (auto* usage = std::get_if<m::usage::Code>(&fault->evidence))
        wire_json::put(&result, "usage_code", static_cast<int>(*usage));
    if (auto* history = std::get_if<history::TableOutcome>(&fault->evidence)) {
        wire_json::put(&result, "history_code", static_cast<int>(history->code));
        if (history->diagnostic == "compact requires nonempty closed left")
            wire_json::put(
                &result, "diagnostic",
                "No closed history is available to compact. Check context capacity, tool definitions and current input.");
        if (history->code == history::TableCode::already_compacted)
            wire_json::put(&result, "history_reason", "summary_only");
        else if (history->diagnostic == "compact requires nonempty closed left")
            wire_json::put(&result, "history_reason", "no_closed_history");
    }
    const auto model_failure = [out = &result](m::Failure const* failure) {
        wire_json::put(out, "model_kind", static_cast<int>(failure->kind));
        wire_json::put(out, "model_extent", static_cast<int>(failure->extent));
        if (failure->http_status)
            wire_json::put(out, "http_status", *failure->http_status);
        // This projection also reaches channels. Only publish bounded local
        // validation reasons, never provider diagnostics or request values.
        if (!failure->diagnostic.empty() && failure->extent == m::Extent::not_submitted &&
            (failure->kind == m::FailureKind::invalid_request ||
             failure->kind == m::FailureKind::unsupported))
            wire_json::put(out, "diagnostic", bounded_diagnostic(failure->diagnostic, 2048));
    };
    if (auto* model = std::get_if<m::Failure>(&fault->evidence))
        model_failure(model);
    if (auto* preparation = std::get_if<m::HostCataloguePrepared>(&fault->evidence)) {
        wire_json::put(&result, "catalogue_code", static_cast<int>(preparation->admission.code));
        wire_json::put(&result, "policy_code",
                       static_cast<int>(preparation->admission.result.decision.code));
        if (preparation->failure)
            model_failure(&*preparation->failure);
        if (preparation->prepared) {
            auto const* measured = &preparation->prepared->budget.count.plan.measured;
            wire_json::put(&result, "budget_code", static_cast<int>(measured->code));
            if (measured->code == m::budget::Code::history_feature &&
                measured->diagnostic == "image input not supported")
                wire_json::put(&result, "diagnostic",
                               "selected endpoint does not support image input");
        }
    }
    if (auto* journal = std::get_if<p::Failure>(&fault->evidence)) {
        wire_json::put(&result, "storage_code", static_cast<int>(journal->code));
        wire_json::put(&result, "storage_extent", static_cast<int>(journal->extent));
        wire_json::put(&result, "system", journal->system);
        wire_json::put(&result, "storage_cleanup", journal->cleanup);
    }
    if (auto* admission = std::get_if<MemoryCheckpointAdmission>(&fault->evidence)) {
        wire_json::put(&result, "checkpoint_code", static_cast<int>(admission->code));
        wire_json::put(&result, "history_code", static_cast<int>(admission->history.code));
        wire_json::put(&result, "cut_code", static_cast<int>(admission->cut));
        wire_json::put(&result, "metadata_code", static_cast<int>(admission->metadata));
        wire_json::put(&result, "storage_code", static_cast<int>(admission->storage.code));
        wire_json::put(&result, "storage_extent", static_cast<int>(admission->storage.extent));
        if (admission->storage.system)
            wire_json::put(&result, "system", admission->storage.system);
        if (admission->contribution_failure) {
            wire_json::put(&result, "module", admission->contribution_failure->module);
            wire_json::put(&result, "manifest_code",
                           static_cast<int>(admission->contribution_failure->code));
        }
    }
    if (auto* recovery = std::get_if<RecoveryEvidence>(&fault->evidence)) {
        wire_json::put(&result, "recovery_stage", cold_restore_stage(recovery->code));
        wire_json::put(&result, "recovery_sequence", recovery->sequence);
        wire_json::put(&result, "storage_code", static_cast<int>(recovery->journal.code));
        wire_json::put(&result, "storage_extent", static_cast<int>(recovery->journal.extent));
        wire_json::put(&result, "system", recovery->journal.system);
        wire_json::put(&result, "storage_cleanup", recovery->journal.cleanup);
        wire_json::put(&result, "manifest_recovery_code", static_cast<int>(recovery->manifest));
        wire_json::put(&result, "manifest_code", static_cast<int>(recovery->manifest_detail.code));
        if (!recovery->manifest_detail.module.empty())
            wire_json::put(&result, "module", recovery->manifest_detail.module);
        if (!recovery->manifest_detail.missing.empty())
            wire_json::put(&result, "missing_modules", recovery->manifest_detail.missing);
        if (!recovery->manifest_detail.extra.empty())
            wire_json::put(&result, "extra_modules", recovery->manifest_detail.extra);
        if (!recovery->manifest_detail.duplicates.empty())
            wire_json::put(&result, "duplicate_modules", recovery->manifest_detail.duplicates);
        wire_json::put(&result, "metadata_code", static_cast<int>(recovery->metadata));
        wire_json::put(&result, "history_code", static_cast<int>(recovery->history.code));
        wire_json::put(&result, "cut_code", static_cast<int>(recovery->cut));
    }
    if (auto* module = std::get_if<PassiveModuleFault>(&fault->evidence)) {
        wire_json::put(&result, "module", module->module);
        wire_json::put(&result, "module_stage", static_cast<int>(module->stage));
        if (auto* manifest = std::get_if<p::manifest::Code>(&module->evidence))
            wire_json::put(&result, "manifest_code", static_cast<int>(*manifest));
        if (auto* domain = std::get_if<PassiveDomainFailure>(&module->evidence)) {
            wire_json::put(&result, "module_code", domain->code);
            wire_json::put(&result, "module_item", domain->index);
            wire_json::put(&result, "storage_code", static_cast<int>(domain->storage.code));
            wire_json::put(&result, "storage_extent", static_cast<int>(domain->storage.extent));
            wire_json::put(&result, "system", domain->storage.system);
            wire_json::put(&result, "storage_cleanup", domain->storage.cleanup);
        }
        if (auto* storage = std::get_if<p::Failure>(&module->evidence)) {
            wire_json::put(&result, "storage_code", static_cast<int>(storage->code));
            wire_json::put(&result, "storage_extent", static_cast<int>(storage->extent));
            wire_json::put(&result, "system", storage->system);
            wire_json::put(&result, "storage_cleanup", storage->cleanup);
        }
        if (auto* transaction = std::get_if<p::snapshot_transaction::Code>(&module->evidence))
            wire_json::put(&result, "transaction_code", static_cast<int>(*transaction));
    }
    if (auto* archive = std::get_if<MemoryArchiveReconcileJoin>(&fault->evidence)) {
        wire_json::put(&result, "archive_transport", static_cast<int>(archive->transport.code));
        wire_json::put(&result, "archive_checkpoint", static_cast<int>(archive->checkpoint.code));
        if (archive->cleanup)
            wire_json::put(&result, "snapshot_cleanup", cleanup_json(&*archive->cleanup));
        if (archive->archive) {
            wire_json::put(&result, "archive_stage", static_cast<int>(archive->archive->stage));
            wire_json::put(&result, "archive_code",
                           static_cast<int>(archive->archive->receipt.code));
            wire_json::put(&result, "archive_extent",
                           static_cast<int>(archive->archive->receipt.extent));
        }
    }
    return result;
}
Json usage_report(m::usage::Report value) {
    Json result = Json::object();
#define PAL_USAGE_TEXT(field) wire_json::put(&result, #field, std::exchange(value.field, {}));
#define PAL_USAGE_UINT(field) wire_json::put(&result, #field, value.field);
#define PAL_USAGE_BOOL(field) wire_json::put(&result, #field, value.field);
#define PAL_USAGE_DOUBLE(field) wire_json::put(&result, #field, value.field);
#define PAL_USAGE_STRINGS(field) wire_json::put(&result, #field, std::exchange(value.field, {}));
#include "pal_native/model_usage_report.def"
#undef PAL_USAGE_TEXT
#undef PAL_USAGE_UINT
#undef PAL_USAGE_BOOL
#undef PAL_USAGE_DOUBLE
#undef PAL_USAGE_STRINGS
    return result;
}
Json usage_json(std::optional<m::usage::Snapshot> value) {
    if (!value)
        return nullptr;
    Json rows = Json::array();
    for (auto row : transfer::Drain{std::exchange(value->by_endpoint, {})})
        rows.push_back(usage_report(transfer::move(row)));
    return {{"scope", std::exchange(value->scope, {})},
            {"started_at", std::exchange(value->started_at, {})},
            {"total", usage_report(std::exchange(value->total, {}))},
            {"keepalive", usage_report(std::exchange(value->keepalive, {}))},
            {"estimated_keepalive_cost", value->estimated_keepalive_cost},
            {"known_cost", value->known_cost},
            {"by_endpoint", transfer::move(rows)}};
}
Json status_json(DialogueStatus value) {
    auto available = value.usage.has_value();
    Json event{
        {"event", "status"},
        {"activity", std::exchange(value.activity, {})},
        {"active_turns", value.active_turns},
        {"endpoint", value.endpoint ? Json(std::exchange(*value.endpoint, {})) : Json(nullptr)},
        {"effort", value.effort ? Json(std::exchange(*value.effort, {})) : Json(nullptr)},
        {"queued_messages", value.queued_messages ? Json(*value.queued_messages) : Json(nullptr)},
        {"queue_scope", value.queued_messages ? "buffered_local_messages" : "unobserved"},
        {"usage", usage_json(std::exchange(value.usage, {}))},
        {"usage_status", available ? "joined_human_model_submissions" : "unavailable"}};
    if (value.active_model)
        wire_json::put(&event, "active_model", std::exchange(*value.active_model, {}));
    if (value.context_window)
        wire_json::put(&event, "context_window", *value.context_window);
    if (value.prompt_cache_policy) {
        auto policy = std::exchange(value.prompt_cache_policy, {}).value();
        wire_json::put(&event, "prompt_cache_policy",
                       {{"dialect", policy.dialect.empty() ? "unavailable"
                                                           : std::exchange(policy.dialect, {})},
                        {"decision", policy.decision.empty() ? "unavailable" : policy.decision},
                        {"breakpoints", policy.decision.empty()
                                            ? Json(nullptr)
                                            : Json(std::exchange(policy.breakpoints, {}))}});
    }
    if (value.pending_snapshot_retirements)
        wire_json::put(&event, "pending_snapshot_retirements", value.pending_snapshot_retirements);
    return event;
}
// The projection consumes only events constructed by this owner, never
// model text or provider data. Keep human text alongside the original
// local diagnostic protocol; no channel-specific command grammar.
namespace {
std::string display_scalar(Json const* value) {
    if (value->is_null())
        return "unavailable";
    if (value->is_string()) {
        auto const* raw = value->get_ptr<std::string const*>();
        if (raw->find_first_of("\r\n\t") == std::string::npos)
            return raw->empty() ? "unavailable" : *raw;
    }
    return value->dump();
}
std::string display_field(Json const* source, char const* name) {
    auto found = source->find(name);
    return found == source->end() ? "unavailable" : display_scalar(&*found);
}
std::string status_count(std::uint64_t count) {
    auto value = std::to_string(count);
    for (auto i = value.size(); i > 3; i -= 3)
        value.insert(i - 3, ",");
    return value;
}
std::string status_decimal(double number, int digits) {
    std::array<char, 336> text{};
    auto result = std::to_chars(text.data(), text.data() + text.size(), number,
                                std::chars_format::fixed, digits);
    if (result.ec != std::errc{})
        return "unavailable";
    return {text.data(), result.ptr};
}
std::string status_percent(double value) {
    return status_decimal(value * 100, 1) + "%";
}
std::string status_literal(std::string_view input) {
    std::string result;
    for (char ch : input) {
        if (std::string_view("\\[]<>&$").find(ch) != std::string_view::npos)
            result += "&#" + std::to_string(ch) + ";";
        else {
            if (std::string_view("`*_~#+-.!|=").find(ch) != std::string_view::npos)
                result += '\\';
            result += static_cast<char>(ch);
        }
    }
    return result;
}
struct StatusCard {
    std::string text;
    void title(std::string_view label) {
        if (!text.empty())
            text += "\n\n";
        text += "**" + std::string(label) + "**\n";
    }
    void row(std::string_view name, std::string value) {
        text += "\n> **" + status_literal(name) + "**: " + status_literal(value);
    }
    void cache_policy(Json policy) {
        title("Cache policy");
        row("Policy", policy.is_object() ? display_field(&policy, "dialect") : "none");
        row("Decision", policy.is_object() ? display_field(&policy, "decision") : "not_planned");
        std::string summary;
        if (policy.is_object() && !policy["breakpoints"].is_array())
            summary.assign("unavailable");
        else if (policy.is_object()) {
            std::vector<std::pair<std::string, unsigned>> counts;
            for (auto point_it = (policy["breakpoints"]).begin();
                 point_it != (policy["breakpoints"]).end(); ++point_it) {
                auto* point = &*point_it;
                auto label = display_scalar(point);
                auto found =
                    std::ranges::find(counts, label, &std::pair<std::string, unsigned>::first);
                if (found == counts.end())
                    counts.emplace_back(transfer::move(label), 1);
                else
                    ++found->second;
            }
            for (auto label_count = counts.cbegin(); label_count != counts.cend(); ++label_count) {
                std::string_view label = label_count->first;
                auto count = label_count->second;
                if (!summary.empty())
                    summary += ", ";
                summary += label;
                if (count > 1)
                    summary += " ×" + std::to_string(count);
            }
        }
        row("Breakpoints", summary.empty() ? "-" : transfer::move(summary));
    }
};
// Consume only the existing owner snapshot. Status must also work during
// a model operation and must never start another catalogue request.
std::string status_card(Json event) {
    StatusCard card;
    card.title("🤖 Pal status");
    card.row("State", display_field(&event, "activity"));
    card.row("Active turns", display_field(&event, "active_turns"));
    card.row("Queued messages", display_field(&event, "queued_messages"));
    if (event.contains("pending_snapshot_retirements"))
        card.row("Physical snapshot cleanup pending",
                 display_field(&event, "pending_snapshot_retirements"));
    auto endpoint = display_field(&event, "endpoint");
    auto usage = std::exchange(event["usage"], {});
    card.title("🤖 LLM status");
    auto effort = display_field(&event, "effort");
    if (event.contains("active_model"))
        endpoint += " (" + display_field(&event, "active_model") + ")";
    if (!usage.is_object()) {
        card.row("Active", endpoint);
        card.row("Thinking level", effort);
        card.row("Usage", "unavailable");
        card.cache_policy(std::exchange(event["prompt_cache_policy"], {}));
        return transfer::move(card).text;
    }
    auto total = std::exchange(usage["total"], {});
    auto rows = std::exchange(usage["by_endpoint"], {});
    auto active = read_range::first(rows.begin(), rows.end(),
                                    [id = display_field(&event, "endpoint")](Json const* row) {
                                        return display_field(row, "endpoint_id") == id;
                                    });
    if (!event.contains("active_model") && active != rows.end())
        endpoint += " (" + display_field(&*active, "model_id") + ")";
    card.row("Active", endpoint);
    card.row("Thinking level", effort);
    card.row("Statistics scope",
             "joined human model submissions since " + display_field(&usage, "started_at"));
    card.title("🧠 Context");
    auto window = event.value("context_window", 0ULL);
    if (active != rows.end() && active->value("latest_usage_reported", false) &&
        active->value("latest_provider_response_count", 0ULL) == 1) {
        auto input = active->value("latest_input_tokens", 0ULL),
             output = active->value("latest_output_tokens", 0ULL);
        auto count = input + output;
        auto size = status_count(count);
        if (window)
            size += " / " + status_count(window) + " tokens (" +
                    status_percent(static_cast<double>(count) / static_cast<double>(window)) + ")";
        else
            size += " tokens";
        card.row("Last request context", transfer::move(size));
        card.text +=
            "\n> **Input**: " + status_count(input) + " · **Output**: " + status_count(output);
    } else if (active != rows.end() && active->value("latest_provider_response_count", 0ULL) > 1) {
        card.row("Last request context", "unavailable (multiple provider responses combined)");
    } else
        card.row("Last request context", "unavailable");
    if (window && (active == rows.end() || !active->value("latest_usage_reported", false) ||
                   active->value("latest_provider_response_count", 0ULL) != 1))
        card.row("Context window", status_count(window) + " tokens");
    card.title("📡 Requests");
    card.row("Logical requests", display_field(&total, "successful_request_count") +
                                     " successful, " +
                                     display_field(&total, "failed_request_count") + " failed");
    card.row("Provider attempts", display_field(&total, "provider_request_count") + " total, " +
                                      display_field(&total, "provider_response_count") +
                                      " completed, " +
                                      display_field(&total, "failed_attempt_count") + " failed");
    auto reported = total.value("reported", false);
    if (!reported)
        card.row("Token usage", "not reported");
    card.title("💾 Prompt cache");
    auto partition = total.value("cache_partition_reported", false);
    auto reads_known = [](Json const* report) {
        auto fields = report->find("reported_fields");
        return report->value("cache_partition_reported", false) ||
               (fields != report->end() &&
                std::find(fields->begin(), fields->end(), "cached_input_tokens") != fields->end() &&
                std::find(fields->begin(), fields->end(), "input_tokens") != fields->end());
    };
    if (reads_known(&total)) {
        card.row("Prompt cache token ratio", status_percent(total.value("token_cache_ratio", 0.)));
        card.row("Prompt cache request hit rate",
                 status_percent(total.value("request_cache_hit_rate", 0.)));
        if (partition)
            card.row("Prompt cache write ratio",
                     status_percent(total.value("cache_write_ratio", 0.)));
    } else
        card.row("Cache breakdown", "unavailable");
    if (reported) {
        auto input = status_count(total.value("input_tokens", 0ULL)) + " total";
        if (partition)
            input += "; " + status_count(total.value("uncached_input_tokens", 0ULL)) +
                     " uncached, " + status_count(total.value("cached_input_tokens", 0ULL)) +
                     " cache reads, " +
                     status_count(total.value("cache_write_input_tokens", 0ULL)) + " cache writes";
        else if (reads_known(&total))
            input += "; " + status_count(total.value("cached_input_tokens", 0ULL)) +
                     " cache reads, writes unavailable";
        card.row("Input tokens", transfer::move(input));
    }
    card.cache_policy(std::exchange(event["prompt_cache_policy"], {}));
    card.title("🗣️ Output");
    auto output =
        reported ? status_count(total.value("output_tokens", 0ULL)) + " total" : "not reported";
    auto coverage = total.value("reasoning_usage_reporting_rate", 0.);
    if (coverage > 0) {
        output += "; " + status_count(total.value("reasoning_tokens", 0ULL)) + " reasoning";
        if (coverage < 1)
            output += " (" + status_percent(coverage) + " breakdown coverage)";
    } else if (reported)
        output += "; reasoning unavailable";
    card.row("Output tokens", transfer::move(output));
    card.title("💰 Billing");
    auto cost = "$" + status_decimal(total.value("cost", 0.), 6);
    if (total.value("cost_complete", false))
        card.row("Provider-reported cost", transfer::move(cost));
    else
        card.row("Known cost subtotal", cost + "; " +
                                            display_field(&total, "cost_unknown_attempt_count") +
                                            " attempts with unknown cost");
    card.row("Cache partition unknown",
             display_field(&total, "cache_partition_unknown_attempt_count") + " attempts");
    card.row("Usage reporting coverage", status_percent(total.value("usage_reporting_rate", 0.)));
    auto keep = std::exchange(usage["keepalive"], {});
    if (keep.value("provider_request_count", 0ULL)) {
        card.title("Cache keep-alive (separate from normal cache ratio)");
        card.row("Attempts", display_field(&keep, "provider_request_count") + " attempts (" +
                                 display_field(&keep, "successful_request_count") +
                                 " successful, " + display_field(&keep, "failed_request_count") +
                                 " failed)");
        card.row("Cache reads", status_count(keep.value("cached_input_tokens", 0ULL)));
        card.row("Known cost", "$" + status_decimal(keep.value("cost", 0.), 6));
        card.row("Estimated total",
                 "$" + status_decimal(usage.value("estimated_keepalive_cost", 0.), 6));
    }
    if (!rows.empty())
        card.title("🔌 By endpoint");
    for (auto row = rows.cbegin(); row != rows.cend(); ++row) {
        auto details = display_field(&*row, "successful_request_count") + " successful, " +
                       display_field(&*row, "failed_request_count") + " failed";
        if (row->value("reported", false))
            details += "; " + status_count(row->value("input_tokens", 0ULL)) + " input";
        if (reads_known(&*row))
            details += ", " + status_percent(row->value("cache_hit_rate", 0.)) + " cache hit";
        card.row(display_field(&*row, "endpoint_id") + " (" + display_field(&*row, "model_id") +
                     ")",
                 transfer::move(details));
    }
    return transfer::move(card).text;
}
}
channel::HumanFrame control_text(Json event) {
    std::string human;
    auto name = event.value("event", std::string{});
    auto diagnostic = event.dump();
    // Owner-authored human text (for example from a plugin-owned event) takes
    // precedence over kernel sentences and is never parsed from the diagnostic.
    if (event.contains("human") && event["human"].is_string() &&
        !event["human"].get_ptr<const std::string*>()->empty())
        return channel::ControlText{event["human"].get<std::string>(), transfer::move(diagnostic)};
    if (name == "models") {
        human.assign("# Model\nActive: **" + status_literal(display_field(&event, "selected")) +
                     "**");
        if (event["entries"].empty())
            human += "\nNo enabled LLM model endpoints are available.";
        else {
            human +=
                "\n\nSelect an endpoint for new turns. Switching requires an idle conversation. Incompatible history requires confirmed Compact first.";
            std::vector<std::string> providers;
            for (auto entry_it = (event["entries"]).begin(); entry_it != (event["entries"]).end();
                 ++entry_it) {
                auto* entry = &*entry_it;
                auto provider = entry->value("provider", std::string{"Other"});
                if (std::ranges::find(providers, provider) == providers.end())
                    providers.push_back(transfer::move(provider));
            }
            for (auto provider = providers.cbegin(); provider != providers.cend(); ++provider) {
                human += "\n\n**" + status_literal(*provider) + "**";
                for (auto entry_it = (event["entries"]).begin();
                     entry_it != (event["entries"]).end(); ++entry_it) {
                    auto* entry = &*entry_it;
                    if (entry->value("provider", std::string{"Other"}) != *provider)
                        continue;
                    auto label = status_literal(display_field(entry, "endpoint"));
                    auto details =
                        display_field(entry, "model") + ", " + display_field(entry, "shape");
                    if (entry->contains("context_window"))
                        details += ", context " + display_field(entry, "context_window");
                    if (entry->contains("max_output_tokens"))
                        details += ", max output " + display_field(entry, "max_output_tokens");
                    if ((*entry)["endpoint"] == event["selected"])
                        label.assign("**" + label + " (active)**");
                    human += "\n- " + label + " — " + status_literal(details);
                }
            }
            human +=
                "\n\nUse `/model <endpoint>` to inspect a model or `/model <endpoint> <effort>` to assess switching.";
        }
    } else if (name == "compacted") {
        human.assign("Context compacted.");
    } else if (name == "compact_unchanged") {
        human.assign("Context is already compacted. No new model request was sent.");
    } else if (name == "reset") {
        human.assign(
            event.value("personal_cleared", false)
                ? "Working dialogue reset and personal background card cleared. Searchable history is preserved in the archive."
                : "Working dialogue reset. Searchable history is preserved in the archive.");
        if (event.contains("pending_snapshot_retirements"))
            human += "\nPhysical snapshot cleanup pending: " +
                     display_field(&event, "pending_snapshot_retirements") +
                     ". Unconfirmed cleanup will be retried after recovery.";
    } else if (name == "reset_cancelled") {
        human.assign("Reset cancelled.");
    } else if (name == "effort_view") {
        human.assign("# Thinking level");
        for (auto entry_it = (event["entries"]).begin(); entry_it != (event["entries"]).end();
             ++entry_it) {
            auto* entry = &*entry_it;
            human += "\nModel: **" + status_literal(display_field(entry, "endpoint")) +
                     "**\nCurrent: **" + status_literal(display_field(entry, "level")) + "**";
            human += "\n\nAvailable: ";
            bool first = true;
            for (auto level_it = ((*entry)["levels"]).begin();
                 level_it != ((*entry)["levels"]).end(); ++level_it) {
                auto* level = &*level_it;
                if (!first)
                    human += ", ";
                human += status_literal(display_scalar(level));
                first = false;
            }
            if (first)
                human += "none";
            if (!entry->value("updates", false))
                human += " (no live effort update)";
        }
        if (event["entries"].empty())
            human += "\nNo thinking levels are available.";
        else
            human +=
                "\nUse `/think <level>` for the active model, or `/model <endpoint> <effort>` to assess switching to another.";
    } else if (name == "advice") {
        if (event.value("confirmable", false))
            human.assign("Switch to this model for new turns?");
        else if (event.value("native_compact", false))
            human.assign(
                "Use the current model’s native compaction before switching? This replaces active history and may incur charges. The target will be checked again.");
        else if (event.value("compact_confirmable", false))
            human.assign(
                "Compact is required before switching. A summary will replace the active history and may omit details.");
        else if (!event.value("fixed_fits", false))
            human.assign(
                "Model switch unavailable: the fixed prompt does not fit the target model.");
        else if (event.value("compact_required", false))
            human.assign(
                "Model switch requires compaction, but cannot be confirmed for this target.");
        else
            human.assign("Model switch is not available for confirmation.");
        human.assign(
            "# Model switch\n\n" + human +
            "\n\nTarget model: " + status_literal(display_field(&event, "target_endpoint")) +
            "\nTarget thinking level: " + status_literal(display_field(&event, "target_effort")));
        if (event.value("cold_cache_possible", false))
            human.append("\n\nThe first request on the target may be billed at the uncached rate.");
        if (event.value("confirmable", false) || event.value("compact_confirmable", false))
            human += event.value("compact_confirmable", false)
                         ? "\n\nSend /confirm within 5 minutes to compact and switch."
                         : "\n\nSend /confirm within 5 minutes to switch.";
        if (event.value("confirmable", false) || event.value("compact_confirmable", false))
            diagnostic += "\nConfirm with /confirm.";
    } else if (name == "selected") {
        human.assign("**Model switched**\n\nActive model: " +
                     status_literal(display_field(&event, "endpoint")) +
                     "\nThinking level: " + status_literal(display_field(&event, "effort")));
        if (event.contains("compact_checkpoint"))
            human += "\nConversation compacted before switching.";
    } else if (name == "effort") {
        human.assign("**Thinking level updated**\n\nThinking level: " +
                     status_literal(display_field(&event, "level")) +
                     "\nThis setting applies to future turns.");
    } else if (name == "control_panel") {
        human.assign("# Pal Control Panel\n\n**Commands**");
        for (auto entry = event["commands"].begin(); entry != event["commands"].end(); ++entry)
            human += "\n- **" + status_literal(display_field(&*entry, "usage")) + "** — " +
                     status_literal(display_field(&*entry, "description"));
    } else if (name == "cache_policy") {
        auto state = std::exchange(event["state"], {});
        StatusCard policy;
        policy.text.assign("# Cache policy\nCurrent: **" +
                           status_literal(display_field(&state, "mode")) + "**" +
                           (state.value("enabled", false) ? " (enabled)" : " (disabled)"));
        policy.text +=
            "\n\n**reminder** — Manual Compact\nNotify before the estimated cache deadline. No paid heartbeats."
            "\n\n**keep-alive** — Automatic renewal\nUse bounded paid requests on eligible idle caches. "
            "The final action can automatically Compact the conversation. Unsupported routes fall back to reminders.\n";
        if (!state.value("enabled", false))
            policy.text += "\n**Both policies are currently disabled.**\n";
        policy.row("Lead time", display_field(&state, "lead_seconds") + " seconds");
        policy.row("Minimum prefix", display_field(&state, "min_prefix_tokens") + " tokens");
        if (state.contains("cache_observation_code"))
            policy.row("Cache observation", "unavailable");
        if (state["cache"].is_object()) {
            policy.row("Cache eligibility", display_field(&state["cache"], "reason"));
            if (state["cache"].contains("anchor_remaining_ttl_seconds"))
                policy.row("Estimated time remaining",
                           display_field(&state["cache"], "anchor_remaining_ttl_seconds") +
                               " seconds");
        }
        human.assign(transfer::move(policy).text);
    } else if (name == "log_state") {
        human.assign(event.value("enabled", false) ? "**Debug log:** **on**"
                                                   : "**Debug log:** **off**");
        human += "\n\nUse /log start or /log end. Changes apply to new turns only.";
    } else if (name == "model_refreshed") {
        human.assign("**LLM endpoints refreshed.**");
        if (event.contains("enabled_count"))
            human += "\nEnabled endpoints: " + display_field(&event, "enabled_count");
        if (event.contains("endpoint"))
            human +=
                "\nActive endpoint setting: " + status_literal(display_field(&event, "endpoint"));
        for (auto key : {"added", "removed"}) {
            if (!event[key].is_array() || event[key].empty())
                continue;
            human += std::string_view(key) == "added" ? "\nAdded: " : "\nRemoved/disabled: ";
            bool first = true;
            for (auto id = event[key].cbegin(); id != event[key].cend(); ++id) {
                if (!first)
                    human += ", ";
                human += status_literal(display_scalar(&*id));
                first = false;
            }
        }
    } else if (name == "status") {
        human.assign(status_card(transfer::move(event)));
    } else if (event.contains("message") && event["message"].is_string() &&
               !event["message"].get_ptr<const std::string*>()->empty())
        human.assign(event["message"].get<std::string>());
    else
        human.assign(
            "Pal produced an internal control event that has no readable form yet. Check /status and the diagnostic log.");
    return channel::ControlText{transfer::move(human), transfer::move(diagnostic)};
}
// This consumer registers only the exact outstanding native receipt fd.
// Stack ABI pointers are scoped to uv_run and physically joined by uv_close.
Json identity_response(identity::ServiceReply value) {
    auto failure = [](identity::StorageReply status) {
        return Json{{"type", "response"},
                    {"ok", false},
                    {"error",
                     {{"kind", "sidecar"},
                      {"message", "Native identity configuration refused"},
                      {"details",
                       {{"storage_code", static_cast<int>(status.code)},
                        {"sqlite_code", status.sqlite_code},
                        {"cleanup_code", status.cleanup_code},
                        {"extent", static_cast<int>(status.extent)}}}}}};
    };
    if (!value.storage)
        return failure(std::exchange(value.storage, {}));
    auto representation_failure = [] {
        // The projection may already have been refreshed. Do not label loss
        // of an unrepresentable response as a failed or rolled-back refresh.
        return Json{
            {"type", "response"},
            {"ok", false},
            {"error",
             {{"kind", "sidecar"},
              {"message",
               "Native identity projection is available but its response cannot be represented"},
              {"details",
               {{"projection_available", true},
                {"prompt_activation", "next_committed_compact_epoch"}}}}}};
    };
    auto snapshot = identity::snapshot_json(transfer::move(value).snapshot);
    if (!snapshot)
        return representation_failure();
    auto parsed = ir::parse_json(*snapshot);
    auto* state = std::get_if<Json>(&parsed);
    // The existing MessagePack RPC cannot represent arbitrary JSON integers
    // beyond its int64/uint64 domain. Refuse rather than lose precision.
    if (!state || !state->is_object())
        return representation_failure();
    return {{"type", "response"},
            {"ok", true},
            {"result",
             {{"status", "ok"},
              {"activation", "live"},
              {"refresh_scope", "resident_projection"},
              {"startup_pinned_fields", Json::array()},
              {"compact_pinned_fields",
               {"display_name", "core_policy", "language", "tone", "vibe", "preferences"}},
              {"prompt_activation", "next_committed_compact_epoch"},
              {"state", std::get<Json>(transfer::move(parsed))}}}};
}
Json configuration_response(ConfigurationReply reply) {
    if (auto* lifecycle = std::get_if<ProviderLifecycleReceipt>(&reply)) {
        if (lifecycle->code != ProviderLifecycleCode::complete)
            return {{"type", "response"},
                    {"ok", false},
                    {"error",
                     {{"kind", "sidecar"},
                      {"message", std::exchange(lifecycle->diagnostic, {})},
                      {"details",
                       {{"extent", lifecycle->code == ProviderLifecycleCode::refused ? 0 : 2},
                        {"provider_id", std::exchange(lifecycle->provider, {})}}}}}};
        return {{"type", "response"},
                {"ok", true},
                {"result",
                 {{"status", "ok"},
                  {"activation", "live"},
                  {"state",
                   {{"provider_id", std::exchange(lifecycle->provider, {})},
                    {"mounted", lifecycle->mounted}}}}}};
    }
    if (auto* failure = std::get_if<configuration::Fault>(&reply))
        return {{"type", "response"},
                {"ok", false},
                {"error",
                 {{"kind", "sidecar"},
                  {"message", "Native configuration route refused"},
                  {"details",
                   {{"stage", static_cast<int>(failure->stage)},
                    {"module_code", static_cast<int>(failure->module)},
                    {"port_code", static_cast<int>(failure->port)}}}}}};

    if (std::holds_alternative<identity::ServiceReply>(reply))
        return identity_response(std::get<identity::ServiceReply>(transfer::move(reply)));
    if (auto* failure = std::get_if<identity::ReadFailure>(&reply)) {
        Json details{{"transport_code", static_cast<int>(failure->transport.code)},
                     {"system", failure->transport.system},
                     {"cleanup", failure->transport.cleanup},
                     {"physical_joined", failure->joined.has_value()}};
        if (failure->joined) {
            wire_json::put(&details, "storage_code", static_cast<int>(failure->joined->code));
            wire_json::put(&details, "sqlite_code", failure->joined->sqlite_code);
            wire_json::put(&details, "storage_cleanup", failure->joined->cleanup_code);
        }
        return {{"type", "response"},
                {"ok", false},
                {"error",
                 {{"kind", "sidecar"},
                  {"message", "Native identity lane receipt failed"},
                  {"details", transfer::move(details)}}}};
    }
    auto* cache_observed = std::get_if<m::HostCacheConfigurationObservation>(&reply);
    auto* cache_configuration = cache_observed
                                    ? &cache_observed->configuration
                                    : std::get_if<m::cache_configuration::Receipt>(&reply);
    if (auto* cache = cache_configuration) {
        auto failure =
            [code = static_cast<int>(cache->storage.code), sql = cache->storage.sqlite_code,
             cleanup = cache->storage.cleanup_code,
             extent = static_cast<int>(cache->storage.extent)](std::string_view message) -> Json {
            return {{"type", "response"},
                    {"ok", false},
                    {"error",
                     {{"kind", "sidecar"},
                      {"message", message},
                      {"details",
                       {{"storage_code", code},
                        {"sqlite_code", sql},
                        {"cleanup_code", cleanup},
                        {"extent", extent}}}}}};
        };
        if (!cache->storage || !cache->current)
            return failure("Native cache configuration refused");
        auto view = std::exchange(cache->current, {}).value();
        auto number = [](std::string_view text) -> std::optional<std::uint64_t> {
            std::uint64_t result{};
            auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                return {};
            return result;
        };
        auto lead = number(view.lead_seconds), minimum = number(view.min_prefix_tokens);
        if (!lead || !minimum)
            return failure("Cache configuration values exceed local presentation range");
        Json state{{"mode", view.mode == m::cache_configuration::Mode::keep_alive ? "keep-alive"
                                                                                  : "reminder"},
                   {"enabled", view.enabled},
                   {"lead_seconds", *lead},
                   {"min_prefix_tokens", *minimum}};
        if (cache_observed && cache_observed->reminder) {
            auto* value = &*cache_observed->reminder;
            if (value->code != m::HostCatalogCode::ok) {
                // Settings may already be committed. Preserve that receipt and
                // distinguish a refused observation from known ineligibility.
                wire_json::put(&state, "cache", nullptr);
                wire_json::put(&state, "cache_observation_code", static_cast<int>(value->code));
            } else {
                auto reason = value->reason;
                auto* observed = &value->observation;
                std::string_view why = reason == m::HostCatalogueReminderReason::no_active_endpoint
                                           ? "no_active_endpoint"
                                       : reason == m::HostCatalogueReminderReason::cache_disabled
                                           ? "cache_disabled"
                                       : !observed->present ? "no_successful_response"
                                       : observed->eligible ? "estimated_response_lifetime"
                                                            : "estimated_lifetime_elapsed";
                Json snapshot{{"eligible", observed->present && observed->eligible},
                              {"estimated", true},
                              {"reason", why}};
                if (reason == m::HostCatalogueReminderReason::observed && observed->present) {
                    wire_json::put(&snapshot, "anchor_epoch",
                                   std::exchange(observed->basis.epoch, {}));
                    wire_json::put(&snapshot, "anchor_ttl_seconds", observed->basis.ttl);
                    wire_json::put(&snapshot, "anchor_remaining_ttl_seconds", observed->remaining);
                    wire_json::put(&snapshot, "context_tokens", observed->context_tokens);
                    wire_json::put(&snapshot, "prefix_tokens", observed->context_tokens);
                    wire_json::put(&snapshot, "tokens_source",
                                   observed->provider_tokens ? "provider_usage" : "local_estimate");
                    wire_json::put(&snapshot, "ttl_source",
                                   std::exchange(observed->basis.source, {}));
                    wire_json::put(&snapshot, "endpoint_id",
                                   std::exchange(observed->basis.endpoint, {}));
                    wire_json::put(&snapshot, "model_id", std::exchange(observed->basis.model, {}));
                    wire_json::put(&snapshot, "provider_id",
                                   std::exchange(observed->basis.provider, {}));
                    wire_json::put(&snapshot, "response_returned_at",
                                   std::exchange(observed->utc, {}));
                }
                wire_json::put(&state, "cache", transfer::move(snapshot));
            }
        }
        return {{"type", "response"},
                {"ok", true},
                {"result",
                 {{"status", "ok"},
                  {"activation", "on_start"},
                  {"state", transfer::move(state)},
                  {"timer_owner", "not_mounted"}}}};
    }
    if (auto* inspection = std::get_if<MemoryInspectionReceipt>(&reply)) {
        namespace l3 = memory::l3_inventory;
        auto refused = [](std::string message, Json details) -> Json {
            return {{"type", "response"},
                    {"ok", false},
                    {"error",
                     {{"kind", "sidecar"},
                      {"message", transfer::move(message)},
                      {"details", transfer::move(details)}}}};
        };
        if (auto* failure = std::get_if<l3::InspectionFailure>(&inspection->outcome)) {
            auto extent = failure->transport.extent;
            if (inspection->query == ConfigurationQuery::memory_swap_cancel && failure->joined) {
                if (auto* value = std::get_if<l3::SwapStatusSnapshot>(&*failure->joined))
                    extent = value->pause_committed ? persistence::Extent::committed
                                                    : persistence::Extent::not_applied;
                else if (auto* fault = std::get_if<l3::Fault>(&*failure->joined))
                    extent = fault->extent;
            }
            return refused("Native memory inventory lane receipt failed",
                           {{"transport_code", static_cast<int>(failure->transport.code)},
                            {"system", failure->transport.system},
                            {"cleanup", failure->transport.cleanup},
                            {"physical_joined", failure->joined.has_value()},
                            {"extent", static_cast<int>(extent)}});
        }
        auto outcome = std::get<l3::Outcome>(std::exchange(inspection->outcome, {}));
        if (auto* fault = std::get_if<l3::Fault>(&outcome)) {
            Json details{{"stage", static_cast<int>(fault->stage)},
                         {"system", fault->system},
                         {"sqlite", fault->sqlite},
                         {"cleanup", fault->cleanup}};
            if (memory_swap_query(inspection->query)) {
                wire_json::put(&details, "extent", static_cast<int>(fault->extent));
                std::string diagnostic = inspection->query == ConfigurationQuery::memory_swap_cancel
                                             ? "Native memory swap pause refused"
                                             : "Native memory swap status refused";
                if (fault->stage == l3::Stage::swap_job) {
                    if (fault->sqlite == SQLITE_NOTFOUND)
                        diagnostic.assign("Unknown memory swap job");
                    else if (fault->sqlite == SQLITE_MISUSE)
                        diagnostic.assign("Invalid memory swap job identity");
                    else if (fault->sqlite == SQLITE_CORRUPT)
                        diagnostic.assign("Invalid or unrepresentable memory swap job record");
                    else if (fault->sqlite == SQLITE_AUTH)
                        diagnostic.assign("Memory swap job is not owned by this migration owner");
                    else if (fault->sqlite == SQLITE_BUSY)
                        diagnostic.assign("Native memory swap pause is busy");
                }
                return refused(transfer::move(diagnostic), transfer::move(details));
            }
            return refused("Native memory inventory refused", transfer::move(details));
        }
        if (auto* worker = std::get_if<l3::SwapWorkerFault>(&outcome)) {
            Json details{{"stage", worker->stage},
                         {"system", worker->system},
                         {"sqlite", worker->sqlite},
                         {"cleanup", worker->cleanup},
                         {"extent", worker->extent},
                         {"physical", worker->physical},
                         {"launch_extent", worker->launch_extent},
                         {"work_error", worker->work_error}};
            if (!worker->job_id.empty())
                wire_json::put(&details, "job_id", std::exchange(worker->job_id, {}));
            return refused(std::exchange(worker->diagnostic, {}), transfer::move(details));
        }
        if (memory_swap_query(inspection->query)) {
            auto* status = std::get_if<l3::SwapStatusSnapshot>(&outcome);
            if (!status)
                return refused("Native memory swap status receipt kind mismatch", Json::object());
            auto parsed = ir::parse_json(status->job);
            auto* state = std::get_if<Json>(&parsed);
            if (!state || !state->is_object())
                return refused(
                    "Memory swap status exceeds local presentation range",
                    {{"extent", static_cast<int>(status->pause_committed
                                                     ? persistence::Extent::committed
                                                     : persistence::Extent::not_applied)}});
            wire_json::put(state, "running", status->running);
            wire_json::put(state, "active_generation", std::exchange(status->generation, {}));
            wire_json::put(state, "active_provider_id", std::exchange(status->provider, {}));
            return {{"type", "response"},
                    {"ok", true},
                    {"result",
                     {{"status", status->failed ? "error" : "ok"},
                      {"activation", status->activated ? "live" : "pending"},
                      {"state", std::get<Json>(transfer::move(parsed))}}}};
        }
        if (inspection->query == ConfigurationQuery::memory_refresh) {
            auto* refresh = std::get_if<memory::index_refresh::Receipt>(&outcome);
            if (!refresh)
                return refused("Native index refresh receipt kind mismatch", Json::object());
            if (refresh->code != memory::index_refresh::Code::completed)
                return refused(
                    refresh->diagnostic.empty() ? "Native index refresh outcome unconfirmed"
                                                : std::exchange(refresh->diagnostic, {}),
                    {{"extent",
                      static_cast<int>(refresh->code == memory::index_refresh::Code::refused
                                           ? persistence::Extent::not_applied
                                           : persistence::Extent::unknown)}});
            if (refresh->provider.empty())
                return refused("Native index refresh provider mismatch",
                               {{"extent", static_cast<int>(persistence::Extent::unknown)}});
            auto parsed = ir::parse_json(refresh->state);
            auto* state = std::get_if<Json>(&parsed);
            if (!state || !state->is_object() || !state->contains("refreshed") ||
                !(*state)["refreshed"].is_number_integer() || (*state)["refreshed"] < 0 ||
                (*state)["refreshed"] > 10000 || !state->contains("vector_available") ||
                !(*state)["vector_available"].is_boolean())
                return refused("Native index refresh receipt invalid",
                               {{"extent", static_cast<int>(persistence::Extent::unknown)}});
            auto nonempty = [state](std::string_view key) {
                auto value = state->find(key);
                if (value == state->end() || value->is_null())
                    return false;
                if (value->is_boolean())
                    return value->get<bool>();
                if (value->is_number())
                    return *value != 0;
                if (value->is_string())
                    return !value->get_ptr<const std::string*>()->empty();
                return !value->empty();
            };
            bool failed = nonempty("last_embedding_error") || nonempty("read_only") ||
                          (state->contains("detail") &&
                           (*state)["detail"] == "embedding-provider-unavailable");
            wire_json::put(state, "provider_id", std::exchange(refresh->provider, {}));
            return {{"type", "response"},
                    {"ok", true},
                    {"result",
                     {{"status", failed ? "error" : "ok"},
                      {"activation", "live"},
                      {"state", std::get<Json>(transfer::move(parsed))}}}};
        }
        // This graph owns storage, not an embedding plugin instance. Never
        // invent health, a mounted provider, or an active model tool route.
        Json state;
        if (inspection->query == ConfigurationQuery::memory_providers) {
            auto* roster = std::get_if<l3::ProviderSnapshot>(&outcome);
            if (!roster)
                return refused("Native memory receipt kind mismatch", Json::object());
            auto ids = std::exchange(roster->declarations, {});
            if (std::ranges::find(ids, roster->provider) == ids.end())
                ids.push_back(roster->provider);
            std::ranges::sort(ids);
            Json items = Json::array();
            for (auto id = ids.cbegin(); id != ids.cend(); ++id)
                items.push_back(
                    {{"provider_id", *id},
                     {"mounted", (roster->mounted && *id == roster->provider) ||
                                     std::ranges::find(roster->mounted_declarations, *id) !=
                                         roster->mounted_declarations.end()}});
            wire_json::replace(
                &state,
                {{"active_provider_id", roster->mounted ? Json(roster->provider) : Json(nullptr)},
                 {"committed_provider_id", std::exchange(roster->provider, {})},
                 {"items", transfer::move(items)}});
        } else {
            auto* value = std::get_if<l3::Snapshot>(&outcome);
            if (!value)
                return refused("Native memory receipt kind mismatch", Json::object());
            auto snapshot = std::get<l3::Snapshot>(transfer::move(outcome));
            auto migration = ir::parse_json(snapshot.migration);
            auto* view = std::get_if<Json>(&migration);
            if (!view || !view->is_object())
                return refused("Memory migration diagnostics exceed local presentation range",
                               Json::object());
            wire_json::replace(
                &state,
                {{"provider_id", "sqlite_vec_l3"},
                 {"mounted", false},
                 {"read_only", true},
                 {"source", "resident_storage"},
                 {"generation_id", std::exchange(snapshot.generation, {})},
                 {"embedding_identity", memory_presentation::embedding_identity(
                                            std::exchange(snapshot.embedding_identity, {}))},
                 {"inventory", memory_presentation::inventory(transfer::move(snapshot).counts)},
                 {"migration", std::get<Json>(transfer::move(migration))}});
        }
        return {{"type", "response"},
                {"ok", true},
                {"result",
                 {{"status", "ok"}, {"activation", "live"}, {"state", transfer::move(state)}}}};
    }
    if (auto* failed = std::get_if<PluginInventoryFailure>(&reply)) {
        auto evidence = failed->evidence;
        return {{"type", "response"},
                {"ok", false},
                {"error",
                 {{"kind", "sidecar"},
                  {"message", "Native installed declaration observation refused"},
                  {"details",
                   {{"stage", static_cast<int>(evidence.stage)},
                    {"code", evidence.detail},
                    {"system", evidence.system}}}}}};
    }
    if (auto* inv = std::get_if<PluginInventoryReceipt>(&reply)) {
        namespace plugins = config::plugins;
        if (!inv->current)
            return {{"type", "response"},
                    {"ok", false},
                    {"error",
                     {{"kind", "sidecar"},
                      {"message", "Native current declaration receipt unavailable"}}}};
        auto project = [](plugins::Roster roster) {
            Json rows = Json::array(), missing = Json::array();
            for (auto row = roster.rows.begin(); row != roster.rows.end(); ++row) {
                auto* facts = &row->manifest;
                rows.push_back(
                    {{"plugin_id", std::exchange(facts->id, {})},
                     {"module_id", std::exchange(facts->module, {})},
                     {"version", std::exchange(facts->version, {})},
                     {"source", facts->source == plugins::Source::first_party ? "first_party"
                                                                              : "third_party"},
                     {"enabled", row->enabled},
                     {"enabled_source", static_cast<int>(row->enabled_source)},
                     {"removal_pending", row->removal_pending},
                     {"requires_plugins", std::exchange(facts->requires_plugins, {})},
                     {"requires_ports", std::exchange(facts->requires_ports, {})},
                     {"channel_types", std::exchange(facts->channel_types, {})}});
            }
            for (auto row = roster.missing.begin(); row != roster.missing.end(); ++row)
                missing.push_back({{"plugin", std::exchange(row->plugin, {})},
                                   {"dependency", std::exchange(row->dependency, {})}});
            return Json{
                {"declarations", transfer::move(rows)},
                {"dependency_order", std::exchange(roster.dependency_order, {})},
                {"missing_dependencies", transfer::move(missing)},
                {"persisted_without_manifest", transfer::move(roster).persisted_without_manifest}};
        };
        auto state = project(std::exchange(inv->declarations, {}));
        wire_json::put(&state, "declaration_scope", "startup_snapshot");
        wire_json::put(&state, "current", project(std::exchange(inv->current, {}).value()));
        wire_json::put(&state["current"], "declaration_scope", "joined_read");
        Json live = Json::array();
        for (auto binding = inv->bindings.begin(); binding != inv->bindings.end(); ++binding) {
            std::string_view facet =
                binding->facet == PluginFacet::checklist_state ? "checklist_state"
                : binding->facet == PluginFacet::cache_control ? "cache_control"
                                                               : "memory_review";
            Json row{{"plugin_id", std::exchange(binding->plugin, {})},
                     {"version", std::exchange(binding->version, {})},
                     {"owner_module", std::exchange(binding->module, {})},
                     {"facet", facet},
                     {"selected", binding->selected}};
            if (binding->mount)
                wire_json::put(&row, "mount", binding->mount);
            if (!binding->provider.empty())
                wire_json::put(&row, "provider", std::exchange(binding->provider, {}));
            live.push_back(transfer::move(row));
        }
        wire_json::put(&state, "native_bindings", transfer::move(live));
        wire_json::put(&state, "complete_plugin_graph", false);
        return {{"type", "response"},
                {"ok", true},
                {"result",
                 {{"status", "ok"}, {"activation", "live"}, {"state", transfer::move(state)}}}};
    }
    if (auto* status = std::get_if<control::RegistryStatus>(&reply)) {
        if (status->code != execution::GateCode::ok)
            return {{"type", "response"},
                    {"ok", false},
                    {"error",
                     {{"kind", "sidecar"},
                      {"message", "Native control catalogue unavailable"},
                      {"details",
                       {{"code", static_cast<int>(status->code)},
                        {"generation", status->generation}}}}}};
        auto count = status->commands.size();
        return {{"type", "response"},
                {"ok", true},
                {"result",
                 {{"status", "ok"},
                  {"activation", "live"},
                  {"state",
                   {{"command_count", count},
                    {"alias_count", status->alias_count},
                    {"commands", std::exchange(status->commands, {})},
                    {"source", "resident_control_registry"}}}}}};
    }
    return {
        {"type", "response"},
        {"ok", false},
        {"error", {{"kind", "sidecar"}, {"message", "Native configuration owner unavailable"}}}};
}
bool turn_result(EventSink const* output, DialogueTurn value) {
    if (m::prompt_debug_failed(value.debug_failure) &&
        !(*output)(DisplayKind::control,
                   {{"event", "prompt_log_failed"},
                    {"diagnostic_only", true},
                    {"diagnostic_code", static_cast<int>(value.debug_failure)}}))
        return false;
    if (value.transient) {
        const bool clean = !value.cleanup && !value.persistence && !value.outstanding_stream &&
                           !value.memory_closed && !value.checkpoint;
        if (clean && value.cancelled && !value.failure &&
            (value.joined || value.extent == m::Extent::not_submitted))
            return (*output)(
                DisplayKind::interrupted,
                {{"event", "side_interrupted"}, {"extent", static_cast<int>(value.extent)}});
        if (clean && !value.failure && !value.cancelled && value.joined && value.response &&
            value.extent == m::Extent::submitted) {
            std::string text;
            for (auto part = value.response->message.parts.begin();
                 part != value.response->message.parts.end(); ++part)
                if (auto* body = std::get_if<ir::Text>(&*part))
                    text += body->text;
            return (*output)(
                DisplayKind::reply,
                {{"event", "side_reply"}, {"text", transfer::move(text)}, {"checkpoint", nullptr}});
        }
        auto reported = (*output)(DisplayKind::failure, {{"event", "side_failed"},
                                                         {"extent", static_cast<int>(value.extent)},
                                                         {"cancelled", value.cancelled},
                                                         {"failure", fault_json(&value.failure)},
                                                         {"cleanup", fault_json(&value.cleanup)}});
        return reported && clean;
    }
    if (value.cancelled && !value.failure && !value.cleanup && !value.persistence &&
        value.memory_closed && !value.outstanding_stream && value.checkpoint &&
        (value.joined || value.extent == m::Extent::not_submitted))
        return (*output)(DisplayKind::interrupted, {{"event", "turn_interrupted"},
                                                    {"extent", static_cast<int>(value.extent)},
                                                    {"checkpoint", value.checkpoint->sequence}});
    if (value.failure || value.cleanup || value.persistence || value.cancelled ||
        !value.memory_closed || !value.joined || value.outstanding_stream || !value.checkpoint ||
        !value.response || !value.history_accepted || value.extent != m::Extent::submitted) {
        auto reported = (*output)(
            DisplayKind::failure,
            {{"event", "turn_failed"},
             {"extent", static_cast<int>(value.extent)},
             {"cancelled", value.cancelled},
             {"history_accepted", value.history_accepted},
             {"failure", fault_json(&value.failure)},
             {"cleanup", fault_json(&value.cleanup)},
             {"persistence", fault_json(&value.persistence)},
             {"accounting_code", value.accounting_failure
                                     ? Json(static_cast<int>(*value.accounting_failure))
                                     : Json(nullptr)},
             {"checkpoint", value.checkpoint ? Json(value.checkpoint->sequence) : Json(nullptr)}});
        return reported && !value.cleanup && !value.persistence && value.memory_closed &&
               !value.outstanding_stream && value.checkpoint.has_value();
    }
    std::string text;
    for (auto part = value.response->message.parts.begin();
         part != value.response->message.parts.end(); ++part)
        if (auto* body = std::get_if<ir::Text>(&*part))
            text += body->text;
    return (*output)(DisplayKind::reply, {{"event", "reply"},
                                          {"text", transfer::move(text)},
                                          {"checkpoint", value.checkpoint->sequence}});
}
Json compact_sequence(DialogueCompactReport const* value) {
    if (!value->checkpoint || !value->checkpoint->transport.ok() ||
        !value->checkpoint->reply.failure.ok())
        return nullptr;
    if (value->reconciliation && value->reconciliation->transport.ok() &&
        value->reconciliation->checkpoint.ok() && value->reconciliation->cleanup &&
        value->reconciliation->cleanup->journal.failure.ok() &&
        value->reconciliation->cleanup->journal.changed)
        return Json(value->reconciliation->cleanup->journal.sequence);
    return Json(value->checkpoint->reply.sequence);
}
bool compact_result(EventSink const* output, DialogueCompactReport value) {
    if (m::prompt_debug_failed(value.debug_failure) &&
        !(*output)(DisplayKind::control,
                   {{"event", "prompt_log_failed"},
                    {"diagnostic_only", true},
                    {"diagnostic_code", static_cast<int>(value.debug_failure)}}))
        return false;
    auto sequence = compact_sequence(&value);
    bool complete = compact_complete(&value);
    Json event{{"event", complete ? "compacted" : "compact_failed"},
               {"checkpoint", transfer::move(sequence)},
               {"installed", value.installed},
               {"extent", static_cast<int>(value.extent)},
               {"ready", value.ready}};
    if (value.proposal_diagnostics)
        wire_json::put(&event, "proposal_diagnostics", value.proposal_diagnostics);
    if (value.opaque_joins)
        wire_json::put(&event, "opaque_joins", value.opaque_joins);
    if (value.reconciliation && value.reconciliation->cleanup)
        wire_json::put(&event, "snapshot_cleanup", cleanup_json(&*value.reconciliation->cleanup));
    if (!complete) {
        if (value.opaque_refusal) {
            wire_json::put(&event, "opaque_refusal",
                           {{"action", static_cast<int>(value.opaque_refusal->action)},
                            {"target", value.opaque_refusal->target},
                            {"diagnostic", value.opaque_refusal->diagnostic}});
        }
        if (value.opaque_budget)
            wire_json::put(&event, "opaque_budget_code",
                           static_cast<int>(value.opaque_budget->code));
        if (value.opaque_settlement)
            wire_json::put(&event, "opaque_settlement", static_cast<int>(*value.opaque_settlement));
        if (value.outstanding_attempt)
            wire_json::put(&event, "opaque_unsettled", true);
        wire_json::put(&event, "failure", fault_json(&value.failure));
        wire_json::put(&event, "cleanup", fault_json(&value.cleanup));
        if (value.accounting_failure)
            wire_json::put(&event, "accounting_code", static_cast<int>(*value.accounting_failure));
        if (value.candidate_failure) {
            wire_json::put(&event, "candidate_code",
                           static_cast<int>(value.candidate_failure->code));
            wire_json::put(&event, "candidate_diagnostic",
                           bounded_diagnostic(value.candidate_failure->diagnostic, 512));
        }
        if (value.stage && value.stage->storage) {
            wire_json::put(&event, "archive_code", static_cast<int>(value.stage->storage->code));
            wire_json::put(&event, "archive_extent",
                           static_cast<int>(value.stage->storage->extent));
        }
        if (value.reconciliation && value.reconciliation->archive) {
            wire_json::put(&event, "reconciliation_stage",
                           static_cast<int>(value.reconciliation->archive->stage));
            wire_json::put(&event, "reconciliation_code",
                           static_cast<int>(value.reconciliation->archive->receipt.code));
            wire_json::put(&event, "reconciliation_extent",
                           static_cast<int>(value.reconciliation->archive->receipt.extent));
        }
    }
    return (*output)(complete ? DisplayKind::control : DisplayKind::failure,
                     transfer::move(event)) &&
           value.ready;
}
bool handoff_result(EventSink const* output, DialogueHandoffReport value) {
    if (value.compact && m::prompt_debug_failed(value.compact->debug_failure) &&
        !(*output)(DisplayKind::control,
                   {{"event", "prompt_log_failed"},
                    {"diagnostic_only", true},
                    {"diagnostic_code", static_cast<int>(value.compact->debug_failure)}}))
        return false;
    auto checkpoint = value.compact ? compact_sequence(&*value.compact) : Json(nullptr);
    auto* selection = value.selection ? &*value.selection : nullptr;
    if (value.ready && !value.failure && selection && selection->code == m::HostSelectionCode::ok &&
        selection->settings_committed && selection->published && selection->setting.view &&
        checkpoint.is_number())
        return (*output)(DisplayKind::control,
                         {{"event", "selected"},
                          {"endpoint", selection->setting.view->active.value_or("")},
                          {"effort", selection->setting.view->effort},
                          {"compact_checkpoint", transfer::move(checkpoint)}});
    Json result{{"event", "handoff_failed"},
                {"ready", value.ready},
                {"compact_checkpoint", transfer::move(checkpoint)},
                {"failure", fault_json(&value.failure)}};
    if (value.compact) {
        wire_json::put(&result, "compact_installed", value.compact->installed);
        wire_json::put(&result, "compact_extent", static_cast<int>(value.compact->extent));
        wire_json::put(&result, "compact_failure", fault_json(&value.compact->failure));
        wire_json::put(&result, "compact_cleanup", fault_json(&value.compact->cleanup));
        if (value.compact->candidate_failure) {
            wire_json::put(&result, "candidate_code",
                           static_cast<int>(value.compact->candidate_failure->code));
            wire_json::put(&result, "candidate_diagnostic",
                           bounded_diagnostic(value.compact->candidate_failure->diagnostic, 512));
        }
    }
    if (value.reassessment && value.reassessment->assessment)
        wire_json::put(&result, "still_requires_compact",
                       value.reassessment->assessment->advice.compact_required);
    if (selection) {
        wire_json::put(&result, "selection_code", static_cast<int>(selection->code));
        wire_json::put(&result, "settings_committed", selection->settings_committed);
        wire_json::put(&result, "settings_extent",
                       static_cast<int>(selection->setting.storage.extent));
    }
    return (*output)(DisplayKind::failure, transfer::move(result)) && value.ready;
}
bool reset_result(EventSink const* output, DialogueResetReport value) {
    Json event{{"event", value.ready ? "reset" : "reset_failed"},
               {"ready", value.ready},
               {"published", value.published},
               {"already_empty", value.already_empty},
               {"checkpoint", value.checkpoint ? Json(*value.checkpoint) : Json(nullptr)}};
    if (value.personal_cleared)
        wire_json::put(&event, "personal_cleared", true);
    if (value.pending_snapshot_retirements)
        wire_json::put(&event, "pending_snapshot_retirements", value.pending_snapshot_retirements);
    if (value.storage && value.storage->cleanup)
        wire_json::put(&event, "snapshot_cleanup", cleanup_json(&*value.storage->cleanup));
    if (!value.ready) {
        wire_json::put(&event, "fault", fault_json(&value.failure));
        if (value.storage) {
            auto* storage = &*value.storage;
            wire_json::put(&event, "storage_phase", static_cast<int>(storage->phase));
            wire_json::put(&event, "source_guard", static_cast<int>(storage->source_guard.code));
            wire_json::put(&event, "source_release",
                           static_cast<int>(storage->source_release.code));
            wire_json::put(&event, "target_guard", static_cast<int>(storage->target_guard.code));
            wire_json::put(&event, "target_release",
                           static_cast<int>(storage->target_release.code));
            if (storage->prior)
                wire_json::put(&event, "prior_archive_code",
                               static_cast<int>(storage->prior->receipt.code));
            if (storage->staged) {
                wire_json::put(&event, "archive_stage_code",
                               static_cast<int>(storage->staged->code));
                wire_json::put(&event, "archive_stage_extent",
                               static_cast<int>(storage->staged->extent));
            }
            if (storage->targeted) {
                wire_json::put(&event, "archive_target_code",
                               static_cast<int>(storage->targeted->code));
                wire_json::put(&event, "archive_target_extent",
                               static_cast<int>(storage->targeted->extent));
            }
            if (storage->saved) {
                wire_json::put(&event, "save_code", static_cast<int>(storage->saved->failure.code));
                wire_json::put(&event, "save_extent",
                               static_cast<int>(storage->saved->failure.extent));
            }
            if (storage->reconciled) {
                wire_json::put(&event, "archive_code",
                               static_cast<int>(storage->reconciled->receipt.code));
                wire_json::put(&event, "archive_stage",
                               static_cast<int>(storage->reconciled->stage));
                wire_json::put(&event, "archive_extent",
                               static_cast<int>(storage->reconciled->receipt.extent));
            }
        }
    }
    return (*output)(value.ready ? DisplayKind::control : DisplayKind::failure,
                     transfer::move(event)) &&
           value.ready;
}
// CLI presentation is deliberately separate from the typed human
// session. No model/control admission or identity selection lives here.
std::string_view refusal_name(HumanRefusal value) noexcept {
    switch (value) {
    case HumanRefusal::unknown_command:
        return "unknown_command";
    case HumanRefusal::no_confirmation:
        return "no_confirmation";
    case HumanRefusal::identity_profile:
        return "identity_profile";
    case HumanRefusal::effort:
        return "effort";
    case HumanRefusal::unknown_endpoint:
        return "unknown_endpoint";
    case HumanRefusal::switch_advice:
        return "switch_advice";
    case HumanRefusal::cache_policy_usage:
        return "cache_policy_usage";
    case HumanRefusal::log_usage:
        return "log_usage";
    case HumanRefusal::no_active_model:
        return "no_active_model";
    }
    std::terminate();
}
std::string_view error_stage(HumanError value) noexcept {
    switch (value) {
    case HumanError::status:
        return "status";
    case HumanError::not_ready:
        return "control_routes";
    case HumanError::invalid_input:
        return "stdin";
    case HumanError::timestamp:
        return "timestamp";
    case HumanError::handoff_prepare:
        return "handoff_prepare";
    case HumanError::selection_wait:
        return "selection_wait";
    case HumanError::selection_commit:
        return "selection_commit";
    case HumanError::compact_prepare:
        return "compact_prepare";
    case HumanError::compact_wait:
        return "compact_wait";
    case HumanError::compact_result:
        return "compact";
    case HumanError::effort_read:
        return "effort_read";
    case HumanError::cache_policy:
        return "cache_policy";
    case HumanError::catalogue_view:
        return "catalogue_view";
    case HumanError::epoch:
        return "epoch";
    case HumanError::fixed_prompt:
        return "fixed_prompt";
    case HumanError::turn_prepare:
        return "turn_prepare";
    case HumanError::turn_wait:
        return "turn_wait";
    case HumanError::turn:
        return "turn";
    case HumanError::reset_prepare:
        return "reset_prepare";
    case HumanError::reset_wait:
        return "reset_wait";
    case HumanError::refresh_wait:
        return "refresh_wait";
    case HumanError::pending_control:
        return "pending_control";
    }
    std::terminate();
}
DisplayResult rendered(bool ok) noexcept {
    return ok ? DisplayResult::more : DisplayResult::failed;
}
bool render_control_fault(EventSink const* output, HumanControlEvidence const* evidence) {
    return !evidence->fault ||
           (*output)(DisplayKind::failure,
                     {{"event", "control_fault"}, {"fault", fault_json(&evidence->fault)}});
}
DisplayResult present(EventSink output, HumanReply value) {
    return std::visit(
        [output = transfer::move(output)](auto item) -> DisplayResult {
            using T = decltype(item);
            if constexpr (std::is_same_v<T, HumanEmpty>)
                return DisplayResult::more;
            else if constexpr (std::is_same_v<T, HumanQuit>)
                return DisplayResult::quit;
            else if constexpr (std::is_same_v<T, DialogueStatus>)
                return rendered(output(DisplayKind::control, status_json(transfer::move(item))));
            else if constexpr (std::is_same_v<T, HumanLogState>)
                return rendered(output(DisplayKind::control,
                                       {{"event", "log_state"}, {"enabled", item.enabled}}));
            else if constexpr (std::is_same_v<T, HumanLogRequest>)
                return rendered(output(DisplayKind::failure,
                                       {{"event", "error"}, {"stage", "unsettled_log_request"}}));
            else if constexpr (std::is_same_v<T, HumanCommandCatalog>) {
                Json commands = Json::array();
                for (auto command : transfer::Drain{transfer::move(item).commands})
                    commands.push_back({{"name", std::exchange(command.name, {})},
                                        {"usage", std::exchange(command.usage, {})},
                                        {"description", std::exchange(command.description, {})}});
                return rendered(
                    output(DisplayKind::control,
                           {{"event", "control_panel"}, {"commands", transfer::move(commands)}}));
            } else if constexpr (std::is_same_v<T, HumanInterruptIdle>)
                return rendered(
                    output(DisplayKind::control, {{"event", "interrupt_idle"},
                                                  {"message", "No active turn to interrupt."}}));
            else if constexpr (std::is_same_v<T, HumanRefused>) {
                Json refusal{{"event", "refused"}, {"reason", refusal_name(item.reason)}};
                if (item.reason == HumanRefusal::no_active_model)
                    wire_json::put(&refusal, "message", "No active model. Select one with /model.");
                if (item.reason == HumanRefusal::log_usage)
                    wire_json::put(&refusal, "message", "Use /log start or /log end.");
                if (item.reason == HumanRefusal::cache_policy_usage)
                    wire_json::put(&refusal, "message", "Use /cache_policy [reminder|keep-alive].");
                if (item.identity) {
                    Json facts{{"invalid_profile", item.identity->invalid_profile}};
                    if (item.identity->storage)
                        wire_json::put(&facts, "storage_code",
                                       static_cast<int>(*item.identity->storage));
                    if (item.identity->extent)
                        wire_json::put(&facts, "storage_extent",
                                       static_cast<int>(*item.identity->extent));
                    if (item.identity->sqlite)
                        wire_json::put(&facts, "sqlite_code", item.identity->sqlite);
                    if (item.identity->cleanup)
                        wire_json::put(&facts, "cleanup_code", item.identity->cleanup);
                    if (item.identity->transport) {
                        auto failure = *item.identity->transport;
                        wire_json::put(&facts, "transport",
                                       {{"code", static_cast<int>(failure.code)},
                                        {"extent", static_cast<int>(failure.extent)},
                                        {"system", failure.system},
                                        {"cleanup", failure.cleanup}});
                    }
                    wire_json::put(&refusal, "identity", transfer::move(facts));
                }
                return rendered(render_control_fault(&output, &item.evidence) &&
                                output(DisplayKind::failure, transfer::move(refusal)));
            } else if constexpr (std::is_same_v<T, HumanFailed>) {
                if (item.stage != HumanError::selection_commit &&
                    !render_control_fault(&output, &item.control))
                    return DisplayResult::failed;
                Json failure{{"event", "error"}, {"stage", error_stage(item.stage)}};
                if (item.fault)
                    wire_json::put(&failure, "fault", fault_json(&item.fault));
                if (item.pending)
                    wire_json::put(&failure, "pending_code", static_cast<unsigned>(*item.pending));
                output(DisplayKind::failure, transfer::move(failure));
                return DisplayResult::failed;
            } else if constexpr (std::is_same_v<T, HumanCompactRefused>) {
                auto* outcome = std::get_if<history::TableOutcome>(&item.fault.evidence);
                if (item.fault.code == DialogueCode::history && outcome &&
                    outcome->code == history::TableCode::already_compacted)
                    return rendered(
                        output(DisplayKind::control,
                               {{"event", "compact_unchanged"},
                                {"installed", false},
                                {"extent", static_cast<int>(m::Extent::not_submitted)}}));
                return rendered(output(DisplayKind::failure, {{"event", "compact_refused"},
                                                              {"fault", fault_json(&item.fault)}}));
            } else if constexpr (std::is_same_v<T, HumanResetOffered>) {
                Json offer{
                    {"event", "reset_confirmation"},
                    {"request_id", item.request_id},
                    {"checkpoint", item.sequence},
                    {"expires_in", 60},
                    {"confirm", "/reset confirm " + item.request_id},
                    {"message",
                     item.clear_personal
                         ? "Reset working dialogue and clear the personal background card? Searchable history is preserved in the archive."
                         : "Reset working dialogue? Searchable history is preserved in the archive."}};
                if (item.clear_personal)
                    wire_json::put(&offer, "clear_personal", true);
                return rendered(output(DisplayKind::reset_offer, transfer::move(offer)));
            } else if constexpr (std::is_same_v<T, HumanResetCancelled>) {
                return rendered(output(DisplayKind::control, {{"event", "reset_cancelled"}}));
            } else if constexpr (std::is_same_v<T, HumanResetRefused>) {
                return rendered(output(DisplayKind::failure, {{"event", "reset_refused"},
                                                              {"fault", fault_json(&item.fault)}}));
            } else if constexpr (std::is_same_v<T, HumanRefreshSourceRefused>) {
                return rendered(
                    output(DisplayKind::failure, {{"event", "model_refresh_refused"},
                                                  {"source_code", static_cast<int>(item.reason)}}));
            } else if constexpr (std::is_same_v<T, m::HostCatalogueRefreshReceipt>) {
                Json event{{"event", item.code == m::HostCatalogueRefreshCode::ok
                                         ? "model_refreshed"
                                         : "model_refresh_failed"},
                           {"code", static_cast<int>(item.code)},
                           {"generation", item.generation},
                           {"ready", item.ready},
                           {"published", item.published}};
                if (item.catalogue) {
                    if (auto* published = std::get_if<m::HostCatalogReceipt>(&*item.catalogue)) {
                        wire_json::put(&event, "catalogue_code", static_cast<int>(published->code));
                        wire_json::put(&event, "enabled_count", published->count);
                        wire_json::put(&event, "added", std::exchange(published->added, {}));
                        wire_json::put(&event, "removed", std::exchange(published->removed, {}));
                        wire_json::put(&event, "refused", std::exchange(published->refused, {}));
                        wire_json::put(&event, "transports_retired", published->transports_retired);
                        wire_json::put(&event, "keepalive_cleared", published->keepalive_cleared);
                        if (published->failure) {
                            wire_json::put(&event, "effect_kind",
                                           static_cast<int>(published->failure->kind));
                            wire_json::put(&event, "effect_extent",
                                           static_cast<int>(published->failure->extent));
                        }
                    } else if (auto* refused =
                                   std::get_if<m::HostEndpointPolicyInventory>(&*item.catalogue)) {
                        wire_json::put(&event, "policy_code", static_cast<int>(refused->code));
                        wire_json::put(&event, "diagnostic",
                                       std::exchange(refused->diagnostic, {}));
                        wire_json::put(&event, "field", static_cast<int>(refused->field));
                        wire_json::put(&event, "refused", std::exchange(refused->refused, {}));
                    }
                }
                if (item.storage) {
                    wire_json::put(&event, "storage_code", static_cast<int>(item.storage->code));
                    wire_json::put(&event, "storage_extent",
                                   static_cast<int>(item.storage->extent));
                    wire_json::put(&event, "storage_system", item.storage->sqlite_code);
                    wire_json::put(&event, "storage_cleanup", item.storage->cleanup_code);
                }
                if (item.selection) {
                    wire_json::put(&event, "endpoint", item.selection->active.value_or(""));
                    wire_json::put(&event, "effort", item.selection->effort);
                }
                return rendered(output(item.code == m::HostCatalogueRefreshCode::ok
                                           ? DisplayKind::control
                                           : DisplayKind::failure,
                                       transfer::move(event)) &&
                                item.ready);
            } else if constexpr (std::is_same_v<T, HumanAdvice>) {
                auto* result = std::get_if<m::HostCatalogueSwitchReceipt>(&item.receipt.value);
                if (!result || !result->assessment || !item.receipt.target)
                    return DisplayResult::failed;
                Json advice{{"event", "advice"},
                            {"target_endpoint", std::exchange(item.receipt.target->endpoint, {})},
                            {"target_effort", std::exchange(item.receipt.target->level, {})},
                            {"confirmable", item.direct},
                            {"compact_required", result->assessment->advice.compact_required},
                            {"fixed_fits", result->assessment->advice.fixed_fits}};
                if (item.compact)
                    wire_json::put(&advice, "compact_confirmable", true);
                if (item.compact &&
                    result->assessment->advice.strategy == m::SwitchStrategy::native_compact)
                    wire_json::put(&advice, "native_compact", true);
                if ((item.direct || item.compact) && result->assessment->advice.cold_cache_possible)
                    wire_json::put(&advice, "cold_cache_possible", true);
                return rendered(output(DisplayKind::model_advice, transfer::move(advice)));
            } else if constexpr (std::is_same_v<T, m::HostCacheConfigurationObservation>) {
                auto response = configuration_response(ConfigurationReply{transfer::move(item)});
                bool ok = response["ok"].template get<bool>();
                if (ok) {
                    auto payload = std::exchange(response["result"], {});
                    wire_json::put(&payload, "event", "cache_policy");
                    return rendered(output(DisplayKind::control, transfer::move(payload)));
                }
                return rendered(output(DisplayKind::failure,
                                       {{"event", "cache_policy_refused"},
                                        {"error", std::exchange(response["error"], {})}}));
            } else if constexpr (std::is_same_v<T, m::HostCatalogueEffortReadReceipt>) {
                Json entries = Json::array();
                for (auto entry = item.entries.begin(); entry != item.entries.end(); ++entry)
                    entries.push_back({{"endpoint", entry->endpoint},
                                       {"levels", entry->levels},
                                       {"level", entry->effective.value_or("")},
                                       {"updates", entry->updates}});
                return rendered(
                    output(DisplayKind::control,
                           {{"event", "effort_view"}, {"entries", transfer::move(entries)}}));
            } else if constexpr (std::is_same_v<T, m::HostCatalogueEffortReceipt>) {
                return rendered(
                    output(DisplayKind::control,
                           {{"event", "effort"}, {"level", item.setting.view->effort}}));
            } else if constexpr (std::is_same_v<T, m::HostCatalogueViewReceipt>) {
                Json entries = Json::array();
                for (auto entry_it = (item.entries).begin(); entry_it != (item.entries).end();
                     ++entry_it) {
                    auto* entry = &*entry_it;
                    Json row{{"endpoint", entry->endpoint},
                             {"model", entry->model},
                             {"shape", entry->shape}};
                    if (entry->public_summary) {
                        auto parsed = ir::parse_json(*entry->public_summary);
                        auto* summary = std::get_if<ir::Json>(&parsed);
                        if (summary && summary->is_object() &&
                            (*summary)["endpoint_id"] == entry->endpoint)
                            for (auto key : {"provider", "context_window", "max_output_tokens"})
                                if ((*summary)[key].is_string() && (*summary)[key] != "")
                                    wire_json::put(&row, key, (*summary)[key]);
                    }
                    entries.push_back(transfer::move(row));
                }
                return rendered(
                    output(DisplayKind::control, {{"event", "models"},
                                                  {"entries", transfer::move(entries)},
                                                  {"selected", item.selected.value_or("")}}));
            } else if constexpr (std::is_same_v<T, m::HostSelectionReceipt>) {
                return rendered(output(DisplayKind::control,
                                       {{"event", "selected"},
                                        {"endpoint", item.setting.view->active.value_or("")},
                                        {"effort", item.setting.view->effort}}));
            } else if constexpr (std::is_same_v<T, DialogueCompactReport>)
                return rendered(compact_result(&output, transfer::move(item)));
            else if constexpr (std::is_same_v<T, DialogueHandoffReport>)
                return rendered(handoff_result(&output, transfer::move(item)));
            else if constexpr (std::is_same_v<T, DialogueTurn>)
                return rendered(turn_result(&output, transfer::move(item)));
            else if constexpr (std::is_same_v<T, DialogueResetReport>)
                return rendered(reset_result(&output, transfer::move(item)));
        },
        transfer::move(value));
}
namespace {
void diagnostic_log(Json const* event) {
    auto line = "pal-diag " + event->dump() + "\n";
    std::fwrite(line.data(), 1, line.size(), stderr);
    std::fflush(stderr);
}
bool diagnostic_state_event(std::string_view name) {
    return name == "compacted" || name == "compact_unchanged" || name == "reset" ||
           name == "reset_cancelled" || name == "selected" || name == "effort" ||
           name == "model_refreshed" || name == "log_state";
}
void append_sentence(std::string* text, std::string_view sentence) {
    if (sentence.empty())
        return;
    if (!text->empty() && text->back() != ' ' && text->back() != '\n')
        text->push_back(' ');
    text->append(sentence);
}
std::string with_diagnostic_note(std::string text) {
    if (text.empty())
        return text;
    if (text.find("diagnostic log") == std::string::npos)
        append_sentence(&text, "Details are in the diagnostic log.");
    return text;
}
std::string fault_human(Json const* fault) {
    if (!fault->is_object())
        return {};
    if (fault->contains("model_kind") && fault->at("model_kind").is_number_integer()) {
        auto kind = fault->at("model_kind").get<int>();
        auto text = std::string(code_text(model_failure_kind_text, kind));
        if (!text.empty() && kind == static_cast<int>(m::FailureKind::provider) &&
            fault->contains("http_status") && fault->at("http_status").is_number_unsigned()) {
            auto status = " (HTTP " + fault->at("http_status").dump() + ")";
            text.insert(text.size() - 1, status);
        }
        if (!text.empty() && fault->contains("model_extent") &&
            fault->at("model_extent").is_number_integer())
            append_sentence(&text,
                            code_text(model_extent_text, fault->at("model_extent").get<int>()));
        if (!text.empty())
            return text;
    }
    if (fault->contains("history_code") && fault->at("history_code").is_number_integer()) {
        if (fault->value("history_reason", "") == "summary_only")
            return "The only closed history is already a summary. There is nothing more to compact.";
        if (fault->value("history_reason", "") == "no_closed_history")
            return "No closed conversation history is available to compact.";
        auto text = code_text(table_code_text, fault->at("history_code").get<int>());
        if (!text.empty())
            return std::string(text);
    }
    if (fault->contains("candidate_code") && fault->at("candidate_code").is_number_integer()) {
        auto text = code_text(checkpoint_code_text, fault->at("candidate_code").get<int>());
        if (!text.empty())
            return std::string(text);
    }
    if (fault->contains("code") && fault->at("code").is_number_integer()) {
        auto text = code_text(dialogue_code_text, fault->at("code").get<int>());
        if (!text.empty())
            return std::string(text);
    }
    return {};
}
std::string fault_reason(Json const* event, char const* name) {
    auto found = event->find(name);
    return found != event->end() ? fault_human(&*found) : std::string{};
}
std::string compact_failure_human(Json const* event) {
    auto text =
        std::string(event->value("installed", false)
                        ? "Context compaction did not finish cleanly."
                        : "Context compaction did not complete. The conversation was not changed.");
    auto reason = fault_reason(event, "failure");
    if (reason.empty() && event->contains("candidate_code") &&
        event->at("candidate_code").is_number_integer())
        reason.assign(
            std::string(code_text(checkpoint_code_text, event->at("candidate_code").get<int>())));
    if (!reason.empty())
        append_sentence(&text, reason);
    if (event->contains("cleanup") && event->at("cleanup").is_object())
        append_sentence(&text, "Some snapshot cleanup is still pending and will be retried.");
    return text;
}
// Kernel-owned failure events are translated here, at delivery time, from the
// stable codes into plain English. The machine diagnostic is never shown as
// user text; it stays in the protocol frame and is written to the diagnostic
// log by human_frames(). Owner-authored human text wins over the tables.
std::string event_failure_human(Json const* event) {
    if (event->contains("human") && event->at("human").is_string() &&
        !event->at("human").get_ptr<const std::string*>()->empty())
        return event->at("human").get<std::string>();
    auto name = event->value("event", std::string{});
    if (name == "compact_failed")
        return with_diagnostic_note(compact_failure_human(event));
    if (name == "compact_refused") {
        auto text = std::string("Pal cannot compact the conversation right now.");
        auto reason = fault_reason(event, "fault");
        if (!reason.empty())
            append_sentence(&text, reason);
        return with_diagnostic_note(transfer::move(text));
    }
    if (name == "handoff_failed") {
        auto text = std::string("Pal could not switch to the requested model.");
        auto reason = fault_reason(event, "failure");
        if (reason.empty())
            reason.assign(fault_reason(event, "compact_failure"));
        if (reason.empty() && event->contains("candidate_code") &&
            event->at("candidate_code").is_number_integer())
            reason.assign(std::string(
                code_text(checkpoint_code_text, event->at("candidate_code").get<int>())));
        if (!reason.empty())
            append_sentence(&text, reason);
        if (event->value("still_requires_compact", false))
            append_sentence(&text, "The conversation still needs compaction before switching.");
        return with_diagnostic_note(transfer::move(text));
    }
    if (name == "turn_failed" || name == "side_failed") {
        auto text =
            std::string(name == "turn_failed" ? "Pal could not complete this turn."
                                              : "Pal could not complete the side question.");
        if (event->value("cancelled", false))
            append_sentence(&text, "The request was cancelled before it completed.");
        auto reason = fault_reason(event, "failure");
        if (auto detail = event->find("failure");
            detail != event->end() && detail->is_object() &&
            (detail->value("history_reason", "") == "summary_only" ||
             detail->value("history_reason", "") == "no_closed_history"))
            append_sentence(
                &reason,
                "The active turn exceeded the context budget. Check completed tool actions before continuing with smaller inputs or output limits.");
        if (!reason.empty())
            append_sentence(&text, reason);
        if ((event->contains("cleanup") && event->at("cleanup").is_object()) ||
            (event->contains("persistence") && event->at("persistence").is_object()) ||
            (event->contains("accounting_code") && !event->at("accounting_code").is_null()))
            append_sentence(&text, "Some cleanup or saved state could not be confirmed.");
        return with_diagnostic_note(transfer::move(text));
    }
    if (name == "reset_refused") {
        if (event->contains("fault") && event->at("fault").is_object() &&
            event->at("fault").value("code", -1) == static_cast<int>(DialogueCode::stale))
            return "The reset confirmation expired or the conversation changed. Open /reset again to review the current conversation.";
        auto text = std::string("The working dialogue was not reset.");
        auto reason = fault_reason(event, "fault");
        if (!reason.empty())
            append_sentence(&text, reason);
        return with_diagnostic_note(transfer::move(text));
    }
    if (name == "reset_failed") {
        auto text = std::string("The working dialogue reset did not complete.");
        auto reason = fault_reason(event, "fault");
        if (!reason.empty())
            append_sentence(&text, reason);
        return with_diagnostic_note(transfer::move(text));
    }
    if (name == "refused") {
        auto reason = event->value("reason", "");
        if (reason == "no_confirmation")
            return "This choice is no longer available. Open the command again for a fresh selection.";
        if (reason == "unknown_endpoint")
            return "Unknown model. Open /model to see available endpoints.";
        if (reason == "effort")
            return "This thinking level is unavailable. Open /think to see available levels.";
        if (reason == "unknown_command")
            return "Unknown command. Open /control to see available commands.";
        if (reason == "identity_profile")
            return "The saved profile is invalid, so this action cannot be used yet. Fix the profile settings and try again.";
        if (reason == "switch_advice")
            return "Pal cannot switch models from here. Open /model to review the available switches.";
        if (event->contains("message") && event->at("message").is_string() &&
            !event->at("message").get_ptr<const std::string*>()->empty())
            return event->at("message").get<std::string>();
        return "That action was refused.";
    }
    if (name == "control_fault") {
        auto text = std::string("The command did not complete.");
        auto reason = fault_reason(event, "fault");
        if (!reason.empty())
            append_sentence(&text, reason);
        return with_diagnostic_note(transfer::move(text));
    }
    if (name == "error") {
        if (event->value("stage", "") == "unsettled_log_request")
            return "The previous debug-log request is still unsettled. Send /log again after it finishes.";
        return with_diagnostic_note("Pal could not complete that command.");
    }
    if (name == "model_refresh_failed" || name == "model_refresh_refused")
        return with_diagnostic_note(
            "Pal could not refresh the model configuration. Check the endpoint settings and try again.");
    if (name == "cache_policy_refused")
        return with_diagnostic_note(
            "Pal could not update the cache policy. Check the settings and try again.");
    return {};
}
std::string failure_display(Json const* events) {
    if (!events->is_array() || events->empty())
        return {};
    auto text = event_failure_human(&events->front());
    if (text.empty())
        return "Pal could not complete this request. Details are in the diagnostic log.";
    if (events->size() > 1)
        append_sentence(&text, "More than one problem was reported.");
    return text;
}
}
// Adapt presentation only. Native receipts and admission stay exactly
// the same for stdin and local TTY; the socket protocol sees no owner metadata.
channel::HumanFrames human_frames(std::vector<DisplayEvent> events, DisplayResult result,
                                  std::string prefix) {
    channel::HumanFrames frames;
    bool failed = result == DisplayResult::failed, generated = false, interrupted = false;
    Json diagnostics = Json::array();
    for (auto item : transfer::Drain{transfer::move(events)}) {
        auto kind = item.kind;
        auto event = transfer::move(item).body;
        if (kind == DisplayKind::reply) {
            generated = true;
            auto field = event.find("text");
            auto* body = field == event.end() ? nullptr : field->get_ptr<std::string*>();
            if (!body) {
                failed = true;
                diagnostics.push_back({{"event", "presentation_missing_text"}});
                diagnostic_log(&diagnostics.back());
                continue;
            }
            auto text = std::exchange(*body, {});
            if (!text.starts_with(prefix)) {
                failed = true;
                diagnostics.push_back({{"event", "presentation_prefix_mismatch"}});
                diagnostic_log(&diagnostics.back());
            } else if (text.size() > prefix.size()) {
                text.erase(0, prefix.size());
                frames.emplace_back(channel::TextDelta{transfer::move(text)});
            }
            prefix.clear();
        } else if (kind == DisplayKind::reset_offer) {
            frames.emplace_back(
                channel::TextDelta{"**" + event["message"].get<std::string>() +
                                   "**\n\nConfirm within " + display_field(&event, "expires_in") +
                                   " seconds.\n" + event["confirm"].get<std::string>()});
        } else if (kind == DisplayKind::model_advice) {
            frames.emplace_back(control_text(transfer::move(event)));
        } else if (kind == DisplayKind::interrupted) {
            // The historical TTY protocol ends a clean interruption with
            // llm_error + llm_done(interrupted), never with a successful stop.
            interrupted = true;
            prefix.clear();
            frames.emplace_back(
                channel::PresentationFailure{channel::FailureKind::generation, "interrupted"});
        } else if (kind == DisplayKind::failure) {
            diagnostic_log(&event);
            failed = true;
            diagnostics.push_back(transfer::move(event));
        } else if (event.value("diagnostic_only", false)) {
            diagnostic_log(&event);
        } else {
            if (diagnostic_state_event(event.value("event", std::string{})))
                diagnostic_log(&event);
            frames.emplace_back(control_text(transfer::move(event)));
        }
    }
    if (!prefix.empty() && !failed) {
        failed = true;
        diagnostics.push_back({{"event", "presentation_without_terminal"}});
        diagnostic_log(&diagnostics.back());
    }
    if (failed) {
        auto human = failure_display(&diagnostics);
        if (human.empty())
            human.assign("Pal could not complete this request. Details are in the diagnostic log.");
        frames.emplace_back(channel::PresentationFailure{
            channel::FailureKind::terminal,
            diagnostics.empty() ? "Native human request failed." : diagnostics.dump(),
            transfer::move(human)});
    } else
        frames.emplace_back(channel::Completed{
            generated || interrupted ? channel::CompletionKind::generation
                                     : channel::CompletionKind::control,
            interrupted ? channel::FinishReason::interrupted : channel::FinishReason::stop});
    return frames;
}
int startup_error(HumanStartupFailure failure, DiagnosticSink output) {
    using Stage = HumanStartupStage;
    static constexpr std::string_view stages[] = {"root",
                                                  "root_lock",
                                                  "database",
                                                  "deployment",
                                                  "configuration",
                                                  "identity",
                                                  "identity_profile",
                                                  "key",
                                                  "restore_wait",
                                                  "restore",
                                                  "epoch",
                                                  "secret_store",
                                                  "settings",
                                                  "catalogue",
                                                  "timestamp",
                                                  "selection",
                                                  "control_routes",
                                                  "endpoint_migration",
                                                  "memory_inspection",
                                                  "configuration_directory",
                                                  "configured_channel"};
    Json diagnostic{{"event", "error"}, {"stage", stages[static_cast<unsigned>(failure.stage)]}};
    if (auto* channel = std::get_if<channel::LocalSelectionFailure>(&failure.evidence)) {
        wire_json::put(&diagnostic, "channel_code", static_cast<int>(channel->code));
        wire_json::put(&diagnostic, "sqlite", channel->sqlite_code);
        if (channel->provider_stage >= 0) {
            wire_json::put(&diagnostic, "provider_stage", channel->provider_stage);
            wire_json::put(&diagnostic, "provider_system", channel->provider_system);
        }
    } else if (auto* route = std::get_if<configuration::Fault>(&failure.evidence)) {
        wire_json::put(&diagnostic, "configuration_stage", static_cast<int>(route->stage));
        wire_json::put(&diagnostic, "module_code", static_cast<int>(route->module));
        wire_json::put(&diagnostic, "port_code", static_cast<int>(route->port));
    } else if (auto* lock = std::get_if<RuntimeLeaseFailure>(&failure.evidence)) {
        wire_json::put(&diagnostic, "lease_code", static_cast<int>(lock->code));
        wire_json::put(&diagnostic, "system", lock->system);
        wire_json::put(&diagnostic, "directory_cleanup", lock->directory_cleanup);
        wire_json::put(&diagnostic, "package_cleanup", lock->cleanup.package);
        wire_json::put(&diagnostic, "root_cleanup", lock->cleanup.root);
    } else if (auto* bundle = std::get_if<BundleFailure>(&failure.evidence)) {
        wire_json::put(&diagnostic, "bundle_code", static_cast<int>(bundle->code));
        wire_json::put(&diagnostic, "system", bundle->system);
        wire_json::put(&diagnostic, "image", std::exchange(bundle->identity, {}));
        wire_json::put(&diagnostic, "image_cleanup", bundle->image_cleanup);
        wire_json::put(&diagnostic, "directory_cleanup", bundle->directory_cleanup);
    } else if (auto* migration = std::get_if<EndpointMigrationFenceFailure>(&failure.evidence)) {
        wire_json::put(&diagnostic, "migration_code", static_cast<int>(migration->code));
        wire_json::put(&diagnostic, "system", migration->system);
    } else if (auto* cfg = std::get_if<config::DialogueConfigFailure>(&failure.evidence)) {
        Json fields = Json::array();
        for (auto item = cfg->diagnostics.cbegin(); item != cfg->diagnostics.cend(); ++item)
            fields.push_back({{"field", item->field}, {"code", static_cast<int>(item->code)}});
        wire_json::put(&diagnostic, "config_code", static_cast<int>(cfg->code));
        wire_json::put(&diagnostic, "load_code", static_cast<int>(cfg->source));
        wire_json::put(&diagnostic, "line", cfg->line);
        wire_json::put(&diagnostic, "column", cfg->column);
        wire_json::put(&diagnostic, "fields", transfer::move(fields));
    } else if (auto* fault = std::get_if<DialogueFault>(&failure.evidence)) {
        if (failure.stage == Stage::settings || failure.stage == Stage::selection)
            output({{"event", "control_fault"}, {"fault", fault_json(fault)}});
        else
            wire_json::put(&diagnostic, "fault", fault_json(fault));
    } else if (auto* catalogue = std::get_if<m::HostPersistedCatalogueReceipt>(&failure.evidence)) {
        if (auto* refused = std::get_if<m::HostEndpointPolicyInventory>(catalogue)) {
            wire_json::put(&diagnostic, "policy_code", static_cast<int>(refused->code));
            wire_json::put(&diagnostic, "diagnostic", refused->diagnostic);
            wire_json::put(&diagnostic, "refused", refused->refused);
            wire_json::put(&diagnostic, "field", static_cast<int>(refused->field));
        } else if (auto* published = std::get_if<m::HostCatalogReceipt>(catalogue)) {
            wire_json::put(&diagnostic, "catalogue_code", static_cast<int>(published->code));
            wire_json::put(&diagnostic, "refused", published->refused);
        }
    }
    output(transfer::move(diagnostic));
    if (failure.cleanup.configuration_directory) {
        auto route = *failure.cleanup.configuration_directory;
        output({{"event", "error"},
                {"stage", "configuration_close"},
                {"configuration_stage", static_cast<int>(route.stage)},
                {"module_code", static_cast<int>(route.module)},
                {"port_code", static_cast<int>(route.port)}});
    }
    if (!failure.cleanup.controls_closed)
        output({{"event", "error"}, {"stage", "control_close"}});
    if (!failure.cleanup.lease.ok())
        output({{"event", "error"},
                {"stage", "lease_close"},
                {"package_cleanup", failure.cleanup.lease.package},
                {"root_cleanup", failure.cleanup.lease.root}});
    if (!failure.cleanup.memory_inspection.ok())
        output({{"event", "error"},
                {"stage", "memory_inspection_close"},
                {"system", failure.cleanup.memory_inspection.system},
                {"cleanup", failure.cleanup.memory_inspection.cleanup}});
    if (!failure.cleanup.dialogue.closed)
        output({{"event", "error"},
                {"stage", "close"},
                {"fault", fault_json(&failure.cleanup.dialogue.failure)}});
    return 1;
}
}
