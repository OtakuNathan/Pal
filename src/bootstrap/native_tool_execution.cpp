#include "../include/pal_native/stdio_line.hpp"
#include "pal_native/interop/uv/thread/start.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include <format>
#include <iterator>
#include <span>
#include <pal_native/static_flow.hpp>
#include <pal_native/bind_once.hpp>
#include <pal_native/loop_commands.hpp>
#include <pal_native/interop/uv/handle.hpp>
#include <pal_native/storage/owner.hpp>
#include <pal_native/drain.hpp>
#include "tool_snapshot.hpp"
#include "native_tool_execution.hpp"
#include "discovery_controls.hpp"
#include "tool_plugin_management.hpp"
#include "dialogue.hpp"
#include "recall_tool.hpp"
#include "mutation_tool.hpp"
#include "../execution/output_receipt.hpp"
#include "../execution/tool_delivery.hpp"
#include <list>
#include <algorithm>
#include "../detail/notification.hpp"
#include "../detail/tool_completion.hpp"
#include <pal_native/read_range.hpp>
#include <pal_native/variant_access.hpp>
#include <pal_native/thread_affinity.hpp>
#include <cctype>
#include <cstdio>
#include <cerrno>
#include <limits>
#include <map>
#include <fcntl.h>
#include <filesystem>
#include <new>
#include <semaphore>
#include <system_error>
#include <lease/lease.hpp>
#include <executor/uv_executor.h>
#include <pal_native/utf8_whitespace.hpp>
#include <pal_native/json_values.hpp>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <uv.h>
#include <utility/close_gate.h>

#include "../execution/observation_receipt.hpp"

namespace pal::native_v1::execution {
std::optional<ObservationReceipt> prepare_observation(std::vector<ObservationItem> items,
                                                      std::string origin, std::string root) {
    if (items.empty())
        return std::nullopt;
    ObservationReceipt result;
    if (items.size() > 1)
        result.capture.emplace();
    for (std::size_t i = 0; i < items.size(); ++i) {
        auto text = std::exchange(items[i].text, {});
        auto limit = items[i].max_output_chars ? output_limit(items[i].max_output_chars)
                                               : default_inline_chars;
        if (prefix_bytes(text, limit) != text.size()) {
            auto receipt = spill_or_clamp(std::exchange(text, {}), limit, root);
            if (!receipt.capture) {
                if (result.capture)
                    discard_observation(std::exchange(result.capture, {}).value(), root);
                return std::nullopt;
            }
            text.assign(std::exchange(receipt.text, {}));
            auto ref = transfer::move(receipt).capture.value();
            if (!result.capture)
                result.capture.emplace();
            result.capture->snapshots.push_back(
                ir::SnapshotRef{std::exchange(ref.id, {}), std::exchange(ref.path, {}),
                                std::exchange(ref.digest, {}), ref.size,
                                items.size() == 1 ? origin : origin + "-" + std::to_string(i),
                                transfer::move(ref).coverage});
        }
        if (!items[i].prefix.empty())
            text.insert(0, items[i].prefix);
        if (i == 0)
            result.text.assign(transfer::move(text));
        else
            result.capture->parts.push_back(transfer::move(text));
    }
    return result;
}
void discard_observation(ObservationExtras extras, std::string root) {
    for (auto ref : transfer::Drain{std::exchange(extras.snapshots, {})}) {
        auto removed = snapshots::files::remove_snapshot(
            root, {std::exchange(ref.snapshot_id, {}), std::exchange(ref.path, {}),
                   std::exchange(ref.digest, {}), ref.size_bytes,
                   std::exchange(ref.origin_call_id, {}), transfer::move(ref).coverage});
        if (!removed.ok())
            stdio::line(stderr,
                        {"pal-diag {\"event\":\"observation_snapshot_cleanup_failed\",\"errno\":",
                         std::to_string(removed.system_error), "}"});
    }
}
}
namespace pal::native_v1::bootstrap {
namespace {

std::string to_lower_ascii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (char ch : input)
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    return out;
}

std::string trim_whitespace(std::string_view input) {
    std::size_t first = 0;
    while (first < input.size() && std::isspace(static_cast<unsigned char>(input[first])))
        ++first;
    std::size_t last = input.size();
    while (last > first && std::isspace(static_cast<unsigned char>(input[last - 1])))
        --last;
    return std::string(input.substr(first, last - first));
}

// Mirrors Python tool_search_terms for ASCII text: lowercase runs of letters
// and digits, split on every other character. A CJK run is one opaque token,
// the declared difference from legacy jieba segmentation.
execution::search::Words intent_terms(std::string_view text) {
    execution::search::Words terms;
    std::string current;
    bool cjk = false;
    auto flush = [terms = &terms, current = &current] {
        if (current->empty())
            return;
        if (std::ranges::find(*terms, *current) == terms->end())
            terms->push_back(*current);
        current->clear();
    };
    std::size_t position = 0;
    while (position < text.size()) {
        auto const lead = static_cast<unsigned char>(text[position]);
        if (lead < 0x80) {
            auto const lower =
                static_cast<unsigned char>(lead >= 'A' && lead <= 'Z' ? lead + ('a' - 'A') : lead);
            bool const alnum = (lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9');
            if (cjk || !alnum)
                flush();
            cjk = false;
            if (alnum)
                current.push_back(static_cast<char>(lower));
            ++position;
            continue;
        }
        auto const begin = position;
        auto const scalar = utf8::consume_scalar(text, &position);
        if (scalar < 0x4E00 || scalar > 0x9FFF) {
            flush();
            cjk = false;
            continue;
        }
        if (!cjk)
            flush();
        cjk = true;
        current.append(text, begin, position - begin);
    }
    flush();
    return terms;
}

// Tool search expresses intent in English: the searcher is the model itself.
constexpr char search_miss_guidance[] =
    "No tools matched. Search in English with the tool vocabulary: its purpose, objects or search terms; or pass a domain.";

ir::Json facet_payload(execution::CatalogFacets facets) {
    auto rows = [](std::string key, auto counts) {
        auto values = ir::Json::array();
        for (auto it = counts.begin(); it != counts.end(); ++it)
            values.push_back({{key, it->first}, {"count", it->second}});
        return values;
    };
    return {{"namespaces", rows("namespace", std::exchange(facets.namespaces, {}))},
            {"modules", rows("module_id", std::exchange(facets.modules, {}))},
            {"families", rows("family", transfer::move(facets).families)}};
}

ir::ToolDefinition builtin_search_tools_def() {
    ir::ToolDefinition def;
    def.name.assign("search_tools");
    // Keep these examples stable across plugin generations. Only the live catalogue can report availability.
    def.description.assign(R"(Search available indirect tools using a short English query.

Common first-party domains:
- artifact: stored artifacts and attachments
- browser: web page retrieval
- channel: channel endpoints, messages and attachments
- checklist: task progress management
- core: runtime and module status
- emotion: expression and reactions
- execution: execution runtime inspection
- failure: failure history and diagnostics
- file: file reading and editing
- llm: model usage, cache and costs
- memory: recall, history, candidates and dreaming
- plugin: plugin and package management
- shell: commands and session management
- skill: reusable procedures and manuals
- proactive: scheduled tasks
- web: web search
- bunshin: delegated workflows
- lsp: language server operations
- mcp: external MCP tools

Plugins may provide additional domains.
Availability can change during a conversation.

Use search_tools() to discover currently available domains.
Use search_tools(domain=...) to browse a domain.
Omit the domain when unsure where a capability belongs.)");
    wire_json::replace(
        &def.input_schema,
        {{"type", "object"},
         {"properties",
          {{"query", {{"type", "string"}, {"description", "English keyword or tool alias query"}}},
           {"domain", {{"type", "string"}, {"description", "Optional domain filter"}}},
           {"namespace",
            {{"type", "string"},
             {"enum", ir::Json::array({"inspect", "action", "introspection", "operation"})}}},
           {"facets",
            {{"type", "boolean"},
             {"description",
              "Default false. Set true to include namespace/module/family counts for broad-search narrowing."}}},
           {"family", {{"type", "string"}}},
           {"module_name", {{"type", "string"}}},
           {"top_k", {{"type", "integer"}, {"minimum", 1}, {"maximum", 5}}},
           {"tags", {{"type", "array"}, {"items", {{"type", "string"}}}}},
           {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 5}}}}},
         {"additionalProperties", false}});
    return def;
}

ir::ToolDefinition builtin_man_tool_def() {
    ir::ToolDefinition def;
    def.name.assign("man_tool");
    def.description.assign(
        "Inspect the full parameter schema and contract for a discovered tool alias.");
    wire_json::replace(
        &def.input_schema,
        {{"type", "object"},
         {"properties",
          {{"name", {{"type", "string"}}},
           {"view",
            {{"type", "string"},
             {"enum", ir::Json::array({"input", "output", "full"})},
             {"default", "input"},
             {"description",
              "Input contract by default; output/full includes the output schema for provider contract diagnosis."}}}}},
         {"required", ir::Json::array({"name"})},
         {"additionalProperties", false}});
    return def;
}

ir::ToolDefinition builtin_call_tool_def() {
    ir::ToolDefinition def;
    def.name.assign("call_tool");
    def.description.assign(
        "Invoke an indirect tool by its discovered alias with JSON object arguments.");
    wire_json::replace(
        &def.input_schema,
        {{"type", "object"},
         {"properties",
          {{"name",
            {{"type", "string"},
             {"minLength", 1},
             {"pattern", "\\S"},
             {"description",
              "Exact nonempty indirect alias. If no suitable tool exists, report the capability gap instead of calling an empty name."}}},
           {"args",
            {{"type", "object"},
             {"additionalProperties", true},
             {"description",
              "Arguments for the capability. Arguments must match the selected alias's input schema."}}}}},
         {"required", ir::Json::array({"name"})},
         {"additionalProperties", false}});
    return def;
}

ir::ToolDefinition builtin_read_snapshot_def() {
    ir::ToolDefinition def;
    def.name.assign("read_result_snapshot");
    def.description.assign(
        "Read a slice of an oversized tool result spilled to a native result snapshot.");
    wire_json::replace(&def.input_schema,
                       {{"type", "object"},
                        {"properties",
                         {{"snapshot_id",
                           {{"type", "string"},
                            {"description", "Snapshot identifier from the truncated result hint"}}},
                          {"offset",
                           {{"type", "integer"},
                            {"minimum", 0},
                            {"description", "Byte offset into the snapshot"}}},
                          {"limit",
                           {{"type", "integer"},
                            {"minimum", 1},
                            {"maximum", 32768},
                            {"description", "Maximum bytes to read"}}}}},
                        {"required", ir::Json::array({"snapshot_id"})},
                        {"additionalProperties", false}});
    return def;
}

bool valid_snapshot_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96)
        return false;
    return std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '-' || c == '_';
    });
}

namespace snapshot_files = execution::snapshots::files;

void attach_spill(ToolCallResult* out, std::optional<execution::snapshots::Ref> capture) {
    if (!capture)
        return;
    auto ref = *transfer::move(capture);
    ref.origin.assign(out->result.value.call_id);
    out->result.value.snapshot_refs.push_back(
        {ref.id, ref.path, ref.digest, ref.size, ref.origin, ref.coverage});
    auto prev_commit = std::exchange(out->commit_delivery, {});
    lease::access::make_rw(out->commit_delivery)
        .assign(std::function<bool()>{[prev_commit = transfer::move(prev_commit), path = ref.path,
                                       bytes = ref.size]() noexcept {
            struct stat details{};
            return ::lstat(path.c_str(), &details) == 0 && S_ISREG(details.st_mode) &&
                   details.st_size >= 0 && static_cast<std::uint64_t>(details.st_size) == bytes &&
                   (!prev_commit || prev_commit());
        }});
    struct Discard {
        std::function<bool()> previous;
        execution::snapshots::Ref ref;
        bool operator()() noexcept {
            auto root = std::filesystem::path(ref.path).parent_path().string();
            auto removed =
                snapshot_files::remove_snapshot(transfer::move(root), std::exchange(ref, {}));
            return (!previous || previous()) && removed.ok();
        }
    };
    auto previous = std::exchange(out->abort_delivery, {});
    lease::access::make_rw(out->abort_delivery)
        .assign(std::function<bool()>{Discard{transfer::move(previous), transfer::move(ref)}});
}

// Prompt material is indivisible. Admission precedes both publication and
// spill so a rejected attachment cannot leave a partial prompt or a file.
constexpr std::size_t prompt_context_bytes = 256 * 1024;
bool prompt_fits(std::span<history::ToolContextBody const> contexts) noexcept {
    auto remaining = prompt_context_bytes;
    for (auto body = contexts.begin(); body != contexts.end(); ++body) {
        if (body->content.size() > remaining)
            return false;
        remaining -= body->content.size();
    }
    return true;
}

// Charge body and attached output to one invocation. Snapshot
// references, recovery guidance and delivery metadata sit outside the budget.
void budget_receipt(ToolCallResult* out, std::size_t limit, std::string_view root,
                    ContentPurpose purpose) {
    if (!limit)
        return;
    auto publish = [out, root](std::string* text, std::size_t remaining) -> std::size_t {
        if (text->empty())
            return remaining;
        if (execution::prefix_bytes(*text, remaining) == text->size()) {
            return remaining - execution::catalog_text_detail::scalar_count(*text);
        }
        // The random snapshot handle and the clipped preview are presentation only.
        // Preserve facet-supplied comparison text when present.
        if (text == &out->result.value.content && !out->stagnation_text)
            out->stagnation_text.emplace(*text);
        auto receipt = execution::spill_or_clamp(std::exchange(*text, {}), remaining, root);
        text->assign(std::exchange(receipt.text, {}));
        attach_spill(out, transfer::move(receipt).capture);
        return 0;
    };
    auto remaining = publish(&out->result.value.content, limit);
    if (purpose == ContentPurpose::tool_output)
        for (auto body = out->contexts.begin(); body != out->contexts.end(); ++body)
            remaining = publish(&body->content, remaining);
}

std::string make_signature(ir::ToolDefinition const* def) {
    ir::Json doc = {{"name", def->name},
                    {"description", def->description},
                    {"input_schema", def->input_schema}};
    return doc.dump();
}

// Only local schema facts belong in a suggestion. Never copy defaults,
// enumerated values, examples or a provider's pre-rendered signature.
std::string hint_type(ir::Json const* schema, unsigned depth) {
    if (!schema->is_object() || depth >= 8)
        return "value";
    std::vector<std::string> kinds;
    auto add = [kinds = &kinds](std::string kind) {
        if (std::ranges::find(*kinds, kind) == kinds->end())
            kinds->push_back(transfer::move(kind));
    };
    auto primitive = [add](ir::Json const* kind) {
        for (auto label : {"integer", "number", "string", "boolean", "object", "array", "null"})
            if (*kind == label)
                return add(label);
        add("value");
    };
    if (auto type = schema->find("type"); type != schema->end()) {
        if (type->is_array()) {
            for (auto item = (*type).cbegin(); item != (*type).cend(); ++item)
                primitive(&*item);
        } else
            primitive(&*type);
    } else {
        for (auto key : {"anyOf", "oneOf"}) {
            auto choices = schema->find(key);
            if (choices == schema->end() || !choices->is_array())
                continue;
            for (auto choice = (*choices).cbegin(); choice != (*choices).cend(); ++choice)
                add(hint_type(&*choice, depth + 1));
            break;
        }
    }
    std::string result;
    for (auto kind = kinds.cbegin(); kind != kinds.cend(); ++kind) {
        if (!result.empty())
            result += " | ";
        result += *kind;
    }
    return result.empty() ? "value" : result;
}

std::string hint_signature(execution::AliasEntry const* target, ir::Json const* schema) {
    const bool direct = target->mode == execution::Mode::direct;
    std::string out = direct ? target->alias + "("
                             : "call_tool(name=" + ir::Json(target->alias).dump() + ", args={";
    if (schema->contains("type") && (*schema)["type"] != "object")
        out += hint_type(schema, 0);
    else if (auto fields = schema->find("properties");
             fields != schema->end() && fields->is_object()) {
        auto required = schema->find("required");
        std::vector<std::pair<bool, std::string>> keys;
        for (auto [name, _] : fields->items()) {
            bool optional = required == schema->end() || !required->is_array() ||
                            std::find(required->begin(), required->end(), name) == required->end();
            keys.emplace_back(optional, name);
        }
        std::ranges::sort(keys);
        size_t n = 0;
        for (auto [optional, name] : transfer::Drain{transfer::move(keys)}) {
            if (n)
                out += ", ";
            if (n++ == 12) {
                out += "...";
                break;
            }
            out +=
                name.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == name.npos
                    ? name
                    : ir::Json(name).dump();
            out += optional ? "?: " : ": ";
            out += hint_type(&((*fields)[name]), 0);
        }
    }
    return out + (direct ? ")" : "})");
}

// Resolve only after role filtering and native/sidecar composition. Absence
// of an optional target is normal and never creates a dangling suggestion.
bool compile_success_hints(ToolFacetManifest const* manifest,
                           std::unordered_map<std::string, std::string>* compiled) {
    std::unordered_map<std::string, std::string> signatures;
    for (auto row = manifest->success_hints.begin(); row != manifest->success_hints.end(); ++row) {
        std::string hints;
        for (auto link = row->second.cbegin(); link != row->second.cend(); ++link) {
            if (!signatures.contains(link->name)) {
                auto const* routes = &manifest->dispatch.aliases;
                auto peer = std::ranges::find(*routes, link->name, &execution::AliasEntry::alias);
                if (peer == routes->end())
                    continue;
                auto const* rows = &manifest->catalog.rows;
                auto entry = std::ranges::find(*rows, link->name, &execution::CatalogRow::alias);
                if (entry == rows->end())
                    return false;
                auto parsed = ir::parse_json(entry->contract);
                auto* contract = std::get_if<ir::Json>(&parsed);
                if (!contract || !contract->contains("input_schema") ||
                    !(*contract)["input_schema"].is_object())
                    return false;
                signatures.emplace(link->name,
                                   hint_signature(&*peer, &(*contract)["input_schema"]));
            }
            if (hints.empty())
                hints.append("\n\nNext:");
            hints.append("\n")
                .append(signatures.find(link->name)->second)
                .append(" — ")
                .append(link->use_when);
            if (hints.size() > 16384)
                return false;
        }
        if (!hints.empty())
            compiled->emplace(row->first, transfer::move(hints));
    }
    return true;
}

std::string_view retry_label(execution::Retry value) {
    using Retry = execution::Retry;
    switch (value) {
    case Retry::correct_input:
        return "correct_input";
    case Retry::safe:
        return "safe";
    case Retry::reconcile_first:
        return "reconcile_first";
    case Retry::do_not_retry:
        return "do_not_retry";
    }
    return "do_not_retry";
}

std::string_view effect_label(ir::Effect value) {
    using Effect = ir::Effect;
    switch (value) {
    case Effect::none:
        return "none";
    case Effect::not_started:
        return "not_started";
    case Effect::not_applied:
        return "not_applied";
    case Effect::applied:
        return "applied";
    case Effect::unknown:
        return "unknown";
    }
    return "unknown";
}

std::string_view failure_instruction(ir::Effect effect, execution::Retry retry) noexcept {
    using Retry = execution::Retry;
    if (effect == ir::Effect::applied)
        return "Do not repeat the change. Inspect the affected state to recover the result.";
    if (retry == Retry::do_not_retry)
        return "Stop here and report the blocker. Do not retry this operation.";
    if (effect == ir::Effect::unknown || retry == Retry::reconcile_first)
        return "Check the operation's actual state before retrying. If it cannot be verified, stop and ask the user.";
    if (retry == Retry::correct_input)
        return "Check the tool contract and correct the reported input before retrying.";
    return "Check the reported condition first. Retry only once it has cleared.";
}

std::string_view effect_text(ir::Effect effect) noexcept {
    using enum ir::Effect;
    switch (effect) {
    case not_started:
        return "The operation did not start.";
    case not_applied:
        return "The requested change was not applied.";
    case applied:
        return "The operation took effect. Do not repeat applied steps.";
    case unknown:
        return "Outcome unconfirmed. Check the affected state before retrying.";
    case none:
        return {};
    }
    return {};
}
template <class... Args>
void append_format(std::string* target, std::format_string<Args...> format, Args... args) {
    std::vformat_to(std::back_inserter(*target), format.get(), std::make_format_args(args...));
}

void append_model_metadata(ToolCallResult* out, std::string_view metadata_json) {
    const auto receipt = out->receipt;
    const bool failure = !out->result.value.ok && receipt.has_value();
    if (metadata_json.empty() && !failure && out->meta.empty())
        return;
    ir::Json metadata = ir::Json::object();
    if (!metadata_json.empty()) {
        auto decoded = ir::parse_json(metadata_json);
        if (auto* payload = std::get_if<ir::Json>(&decoded); payload && payload->is_object())
            wire_json::replace(&metadata, std::get<ir::Json>(transfer::move(decoded)));
        else
            out->meta.assign("[invalid_tool_metadata] Invalid provider guidance.");
    }
    if (out->failure_advice) {
        wire_json::put(&metadata, "code", std::exchange(out->failure_advice->code, {}));
        wire_json::put(&metadata, "recovery", std::exchange(out->failure_advice->instruction, {}));
        out->failure_advice.reset();
    }
    auto* content = &out->result.value.content;
    auto* meta = &out->meta;
    auto line = [meta](std::string_view text) {
        if (text.empty())
            return;
        if (!meta->empty())
            meta->push_back('\n');
        meta->append(text);
    };
    auto field = [doc = &metadata](const char* key) -> std::string {
        auto i = doc->find(key);
        return i != doc->end() && i->is_string() ? i->get<std::string>() : std::string{};
    };
    auto code = field("code");
    if (code.empty())
        code.assign(field("error_code"));
    if (!code.empty())
        line("[" + code + "]");
    line(field("status_text"));
    auto reason = field("error");
    if (!reason.empty() && reason != *content)
        line(reason);
    if (failure)
        line(effect_text(receipt->effect));
    if (auto rc = metadata.find("returncode"); rc != metadata.end() && rc->is_number_integer())
        line("Exit code: " + rc->dump());
    line(field("delivery_error"));
    if (auto d = metadata.find("details"); d != metadata.end() && d->is_object())
        for (auto [name, item] : d->items())
            if (!item.is_null())
                line(name + ": " + (item.is_string() ? item.get<std::string>() : item.dump()));
    auto advice = field("recovery");
    if (!advice.empty() && advice != *content && advice != reason)
        line(advice);
    bool action = false;
    if (auto actions = metadata.find("affordances");
        actions != metadata.end() && actions->is_array()) {
        for (auto i = actions->cbegin(); i != actions->cend(); ++i) {
            if (!i->is_object() || !i->contains("tool") || !(*i)["tool"].is_string() ||
                !i->contains("arguments") || !(*i)["arguments"].is_object() ||
                !i->contains("reason") || !(*i)["reason"].is_string())
                continue;
            std::string call = (*i)["tool"].get<std::string>() + "(";
            for (auto [key, value] : (*i)["arguments"].items()) {
                if (call.back() != '(')
                    call += ", ";
                append_format(&call, "{}={}", std::string_view(key), value.dump());
            }
            line(call + ") — " + (*i)["reason"].get<std::string>());
            action = true;
        }
    }
    if (failure) {
        auto retry = receipt->retry.value_or(execution::Retry::do_not_retry);
        if (retry == execution::Retry::do_not_retry)
            line("Do not retry.");
        else if (receipt->effect != ir::Effect::unknown && receipt->effect != ir::Effect::applied &&
                 (retry == execution::Retry::reconcile_first || (advice.empty() && !action)))
            line(failure_instruction(receipt->effect, retry));
    }
    constexpr size_t meta_limit = 16 * 1024;
    if (meta->size() > meta_limit ||
        (out->success_hint && out->success_hint->body.size() > meta_limit - meta->size())) {
        out->success_hint.reset();
        meta->assign(
            "[tool_meta_limit] Provider guidance exceeded 16 KiB. Inspect the provider before retrying.");
        if (receipt)
            line(effect_text(receipt->effect));
        if (receipt && receipt->retry == execution::Retry::do_not_retry)
            line("Do not retry.");
    }
    if (meta->empty())
        return;
    if (!out->stagnation_text)
        out->stagnation_text.emplace(*content);
    out->body_bytes = content->size();
    if (!content->empty())
        content->append("\n\n");
    content->append(*meta);
    meta->clear();
}
std::string snapshot_io_reason(std::string_view operation, int error) {
    return "snapshot " + std::string(operation) +
           " failed: " + std::error_code(error, std::generic_category()).message();
}

// Result construction needs only the two routing labels, never the request body.
struct ResultLabel {
    std::string call_id, tool_name;
};
ToolCallResult make_error_result(ResultLabel req, std::string code, std::string message,
                                 std::string retry, std::string provider_id, ir::Effect effect) {
    using Retry = execution::Retry;
    if (retry == "correct_input" &&
        (code == "unavailable" || code == "catalog_error" || code == "invalid_contract"))
        retry.assign("do_not_retry");
    const auto directive = retry == "correct_input"     ? Retry::correct_input
                           : retry == "safe"            ? Retry::safe
                           : retry == "reconcile_first" ? Retry::reconcile_first
                                                        : Retry::do_not_retry;
    const auto advice = code == "unknown_tool" || code == "unknown_alias"
                            ? "Use search_tools to find a currently available alias."
                        : retry == "inspect_storage"
                            ? "Ask the user to check the named subsystem before continuing."
                            : failure_instruction(effect, directive);
    // A local rejection has no business body. Bound reflected input before
    // adding the recovery instruction and keep this structured receipt intact.
    auto detail = execution::clamp_inline_text(transfer::move(message), 2048);
    detail += " ";
    detail += advice;
    ir::Json body = {
        {"ok", false},
        {"error", {{"code", code}, {"message", detail}, {"retry", retry_label(directive)}}}};
    ToolCallResult out;
    out.result.value.call_id.assign(std::exchange(req.call_id, {}));
    out.result.value.name.assign(transfer::move(req).tool_name);
    const bool rejected = code == "missing_execution_context" || code == "invalid_arguments" ||
                          code == "invalid_snapshot_id" || code == "invalid_route" ||
                          code == "unknown_tool" || code == "unknown_alias";
    out.receipt.emplace(
        InvocationReceipt{rejected ? InvocationKind::rejected : InvocationKind::failed,
                          rejected ? ir::Effect::not_started : effect, directive});
    wire_json::put(&body["error"], "effect", effect_label(out.receipt->effect));
    append_format(&out.result.value.content, "[{}] {}", std::string_view(code),
                  std::string_view(detail));
    if (rejected)
        out.result.value.content.append(" ").append(effect_text(out.receipt->effect));
    out.result.value.effect.emplace(out.receipt->effect);
    out.result.value.ok = false;
    out.result.value.status.assign("error");
    out.result.structured_json.emplace(body.dump());
    out.provider_id.assign(transfer::move(provider_id));
    return out;
}
ToolCallResult make_error_result(ResultLabel req, std::string code, std::string message) {
    return make_error_result(transfer::move(req), transfer::move(code), transfer::move(message),
                             "correct_input", "native.execution", ir::Effect::none);
}

ToolCallResult make_error_result(ResultLabel req, std::string code, std::string message,
                                 std::string retry) {
    return make_error_result(transfer::move(req), transfer::move(code), transfer::move(message),
                             transfer::move(retry), "native.execution", ir::Effect::none);
}

ToolCallResult make_error_result(ResultLabel req, std::string code, std::string message,
                                 std::string retry, std::string provider_id) {
    return make_error_result(transfer::move(req), transfer::move(code), transfer::move(message),
                             transfer::move(retry), transfer::move(provider_id), ir::Effect::none);
}

ToolCallResult make_ok_result(ResultLabel req, ir::Json structured, std::string provider_id) {
    auto dumped = structured.dump();
    ToolCallResult out;
    out.result.value.call_id.assign(std::exchange(req.call_id, {}));
    out.result.value.name.assign(transfer::move(req).tool_name);
    out.result.value.content.assign(dumped);
    out.receipt.emplace(InvocationReceipt{InvocationKind::complete, ir::Effect::none});
    out.result.value.effect.emplace(out.receipt->effect);
    out.result.value.ok = true;
    out.result.value.status.assign("ok");
    out.result.structured_json.emplace(transfer::move(dumped));
    out.provider_id.assign(transfer::move(provider_id));
    return out;
}
ToolCallResult make_ok_result(ResultLabel req, ir::Json structured) {
    return make_ok_result(transfer::move(req), transfer::move(structured), "native.execution");
}

// A stable FF worker lane for the optional physical language facet.
// No per-invocation thread creation; its executor drains before thread join.
class FacetWorkerLane {
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::optional<flux_foundry::uv_executor> executor_;
    std::binary_semaphore ready_{0};
    int error_ = UV_EINVAL;
    bool started_ = false;
    static void entry(FacetWorkerLane* self) noexcept {
        auto status = uv_loop_init(&self->loop_);
        if (status) {
            self->error_ = status;
            self->ready_.release();
            return;
        }
        self->executor_.emplace(std::nothrow, &self->loop_, 64, 16);
        self->error_ = self->executor_->error();
        if (self->error_) {
            self->executor_.reset();
            (void)uv_loop_close(&self->loop_);
            self->ready_.release();
            return;
        }
        self->ready_.release();
        (void)uv_run(&self->loop_, UV_RUN_DEFAULT);
        if (uv_loop_close(&self->loop_))
            std::fputs("native tool FF worker loop close failed\n", stderr);
    }

  public:
    FacetWorkerLane() noexcept {
        auto status = interop::start_thread<FacetWorkerLane, entry>(&thread_, this);
        if (status) {
            error_ = status;
            return;
        }
        started_ = true;
        ready_.acquire();
    }
    ~FacetWorkerLane() {
        if (!started_)
            return;
        if (executor_)
            executor_->close();
        if (uv_thread_join(&thread_))
            std::terminate();
    }
    void start_recall(recall_tool::Work work, ToolReplyOwner reply) noexcept {
        work.start(&loop_, transfer::move(reply));
    }
    [[nodiscard]] int error() const noexcept {
        return error_;
    }
    [[nodiscard]] bool submit(flux_foundry::task_wrapper_sbo task) noexcept {
        return !error_ && executor_->try_dispatch_batch(&task, 1) == 1;
    }
};

struct DeliveryPin;
struct FacetState {
    // The host owns the service while mounted. If the host disappears before
    // quiescence, the outstanding FF drain owns the final release. The last
    // ticket takes the owner out before running callbacks or destroying ports.
    std::unique_ptr<FacetState> drain;
    port::Owner<ToolFacet> facet;
    std::unique_ptr<FacetWorkerLane> worker;
    explicit FacetState(port::Owner<ToolFacet> endpoint)
        : facet(transfer::move(endpoint)),
          worker(facet ? storage::try_owner<FacetWorkerLane>() : nullptr) {}
    detail::Notification retired;
    bool alive() const noexcept {
        return !retired.sent();
    }
    flux_foundry::detail::close_gate calls;
    // Only the owner loop mutates the ledger. Workers use the physical ports.
    std::vector<std::function<void()>> waiters;
    // The owner loop accounts for accepted calls, including jobs still queued
    // on the worker and delivery handles retained by history publication.
    struct Pins {
        std::size_t count{}, deadlines{};
        std::function<void(std::uint64_t)> retired;
    };
    std::map<std::uint64_t, Pins> pins;
    // Owner-loop delivery handles may outlive their original admission and
    // submit settlement while the FF gate is already closed to new invocations.
    struct Reservation {
        std::string token;
        std::function<bool()> check_snapshot, remove_snapshot;
        execution::ToolDelivery phase;
        std::function<void(DeliveryPin, ToolFacetDeliveryAction, DeliveryDone)> submit;
        std::size_t refs{};
        bool local_ok = true;
        Reservation(std::string value, std::function<bool()> check, std::function<bool()> remove)
            : token(transfer::move(value)), check_snapshot(transfer::move(check)),
              remove_snapshot(transfer::move(remove)) {}
    };
    std::list<Reservation> reservations;
    std::size_t deliveries{};
    bool active_invocations() const noexcept {
        return read_range::any(pins.cbegin(), pins.cend(), [](auto const* pin) {
            return pin->second.count != pin->second.deadlines;
        });
    }
    bool drained() const noexcept {
        return calls.drained() && !deliveries;
    }
    using TransformKey = std::pair<std::string, std::string>;
    std::map<TransformKey, ToolFacetInvokeRequest> suspended;
    // One immovable owner. Only the physical invocation methods are used on
    // the FF worker, while its admission pin protects both ports. The loop
    // controls all ledger mutations and retains the final release obligation.
    class Endpoint final {
        FacetState* const owner_;

      public:
        explicit Endpoint(FacetState* owner) noexcept : owner_(owner) {}
        Endpoint(Endpoint const&) = delete;
        using Slot = std::list<Reservation>::iterator;
        Slot reserve(std::string token, std::function<bool()> check,
                     std::function<bool()> remove) const noexcept {
            return owner_->reservations.emplace(owner_->reservations.end(), transfer::move(token),
                                                transfer::move(check), transfer::move(remove));
        }
        void erase(Slot slot) const noexcept {
            owner_->reservations.erase(slot);
        }
        void retain(std::uint64_t generation) const noexcept {
            ++owner_->pins[generation].count;
        }
        void retain_deadline(std::uint64_t generation) const noexcept {
            auto it = owner_->pins.try_emplace(generation).first;
            ++it->second.count;
            ++it->second.deadlines;
        }
        void retain_delivery(std::uint64_t generation) const noexcept {
            ++owner_->pins.find(generation)->second.count;
            ++owner_->deliveries;
        }
        void release_delivery(std::uint64_t generation) const noexcept {
            // Retirement may re-enter quiesce or destroy the host. Keep the
            // drain obligation until the generation callback has returned.
            release_generation(generation);
            if (--owner_->deliveries == 0)
                notify_drained();
        }
        bool pinned(std::uint64_t id) const noexcept {
            return owner_->pins.contains(id);
        }
        bool alive() const noexcept {
            return owner_->alive();
        }
        bool active_invocations() const noexcept {
            return owner_->active_invocations();
        }
        bool acquire() const noexcept {
            return owner_->calls.try_acquire();
        }
        void close(std::function<void()> joined) const noexcept {
            if (joined)
                owner_->waiters.push_back(transfer::move(joined));
            // The first close ticket covers discard, including reentrant releases.
            if (!owner_->calls.request_close(true))
                return notify_drained();
            discard_transforms({});
            complete();
        }
        bool suspend(ToolFacetInvokeRequest request) const noexcept {
            auto generation = request.generation;
            TransformKey key{request.turn_id, request.call_id};
            if (owner_->calls.closing() ||
                !owner_->suspended.emplace(transfer::move(key), transfer::move(request)).second)
                return false;
            retain(generation);
            return true;
        }
        void end_turn(std::string turn_id) const noexcept {
            if (owner_->facet)
                (void)owner_->facet->lifecycle(ToolFacetLifecycleKind::end_turn, turn_id, {}, {});
            discard_transforms(turn_id);
        }
        // Only the loop grants a pin. Workers use the protected ports while
        // their pin is live, never borrowing the owning pointers themselves.
        bool available() const noexcept {
            return owner_->worker && !owner_->calls.closing();
        }
        bool mounted() const noexcept {
            return bool(owner_->facet);
        }
        bool submit(flux_foundry::task_wrapper_sbo task) const noexcept {
            return owner_->worker && owner_->worker->submit(transfer::move(task));
        }
        bool asynchronous_delivery() const noexcept {
            return owner_->facet && owner_->facet->asynchronous_delivery();
        }
        bool settle_delivery(std::string token, ToolFacetDeliveryAction action) const noexcept {
            return owner_->facet && owner_->facet->settle_delivery(transfer::move(token), action);
        }
        void start_delivery(std::string token, ToolFacetDeliveryAction action,
                            FacetReplyOwner<int> port) const noexcept {
            owner_->facet->start_delivery(transfer::move(token), action, transfer::move(port));
        }
        void invoke(ToolFacetInvokeRequest req, ToolReplyOwner port) const noexcept {
            owner_->facet->start(transfer::move(req), transfer::move(port));
        }
        void recall(recall_tool::Work item, ToolReplyOwner port) const noexcept {
            owner_->worker->start_recall(transfer::move(item), transfer::move(port));
        }
        void bind(ToolBindingWork item, FacetReplyOwner<ToolBindingOutcome> port) const noexcept {
            owner_->facet->start_bindings(transfer::move(item), transfer::move(port));
        }
        void deadline(std::uint64_t generation, channel::TaskDestinations routes,
                      DeadlineReplyOwner port) const noexcept {
            owner_->facet->start_deadline(generation, transfer::move(routes), transfer::move(port));
        }
        void control(std::uint64_t generation, std::string wire,
                     ControlReplyOwner port) const noexcept {
            owner_->facet->start_control(generation, transfer::move(wire), transfer::move(port));
        }
        void release_generation(std::uint64_t generation) const noexcept {
            auto found = owner_->pins.find(generation);
            if (--found->second.count || !found->second.retired)
                return;
            auto done = std::exchange(found->second.retired, {});
            owner_->pins.erase(found);
            if (alive())
                done(generation);
        }
        void release_deadline(std::uint64_t generation) const noexcept {
            --owner_->pins.find(generation)->second.deadlines;
            release_generation(generation);
        }
        void retire(std::uint64_t generation,
                    std::function<void(std::uint64_t)> done) const noexcept {
            auto found = owner_->pins.find(generation);
            if (found != owner_->pins.end()) {
                if (found->second.count) {
                    lease::access::make_rw(found->second.retired).assign(transfer::move(done));
                    return;
                }
                owner_->pins.erase(found);
            }
            done(generation);
        }
        void discard_transforms(std::optional<std::string_view> turn) const noexcept {
            for (;;) {
                auto found = read_range::first(
                    owner_->suspended.begin(), owner_->suspended.end(),
                    [turn](auto const* item) { return !turn || item->first.first == *turn; });
                if (found == owner_->suspended.end())
                    return;
                auto generation = found->second.generation;
                owner_->suspended.erase(found);
                release_generation(generation);
            }
        }
        void notify_drained() const noexcept {
            if (!owner_->drained())
                return;
            // All physical work and escaped delivery closures have released custody.
            // Destroy the language-owned facet before any waiter may unload its image.
            // Keep the retiring owner alive through reentrant callbacks, with the drain slot already empty.
            auto departing = std::exchange(owner_->drain, {});
            owner_->worker.reset();
            owner_->facet.reset();
            auto done = std::exchange(owner_->waiters, {});
            for (auto callback = done.begin(); callback != done.end(); ++callback)
                if (*callback)
                    (*callback)();
        }
        void complete() const noexcept {
            owner_->calls.release();
            notify_drained();
        }
    } endpoint{this};
    using Route = lease::access::shared_access<Endpoint const, lease::access::shared>;
    Route access = lease::access::make_ro<lease::access::shared>(std::as_const(endpoint));
};
using FacetAccess = FacetState::Route;

// One invocation admission runs through the libuv close callback.
struct InvocationPin {
    FacetAccess state;
    std::uint64_t generation;
    InvocationPin(FacetAccess value, std::uint64_t id)
        : state(transfer::move(value)), generation(id) {
        state->retain(generation);
    }
    InvocationPin(InvocationPin const&) = delete;
    InvocationPin& operator=(InvocationPin const&) = delete;
    [[nodiscard]] DeliveryPin delivery(std::string token, std::function<bool()> check,
                                       std::function<bool()> remove) const noexcept;
    ~InvocationPin() {
        state->release_generation(generation);
        state->complete();
    }
};

// Each independently retained delivery callback and queued delivery job
// borrows the same facet via Lease. Only the owner loop copies or drops a
// handle. A worker borrows the job and never touches the generation ledger.
struct DeliveryPin {
    FacetAccess state;
    std::uint64_t generation;
    std::list<FacetState::Reservation>::iterator slot;
    DeliveryPin(DeliveryPin const& prior)
        : state(prior.state), generation(prior.generation), slot(prior.slot) {
        retain();
    }
    // A moved Lease is empty. Only its destination retains the delivery slot.
    DeliveryPin(DeliveryPin&&) noexcept = default;
    DeliveryPin& operator=(DeliveryPin const&) = delete;
    DeliveryPin& operator=(DeliveryPin&&) = delete;
    ~DeliveryPin() {
        if (!state || !generation)
            return;
        if (slot->refs == 1)
            settle_abandoned();
        if (!--slot->refs)
            state->erase(slot);
        state->release_delivery(generation);
    }

    // Admit before any snapshot effect. Only the owner loop touches this slot.
    bool begin(ToolFacetDeliveryAction action) const noexcept {
        switch (action) {
        case ToolFacetDeliveryAction::commit:
            if (!slot->phase.commit())
                return false;
            if (slot->check_snapshot && !slot->check_snapshot())
                return finish(false);
            return true;
        case ToolFacetDeliveryAction::abort:
            if (!slot->phase.abort())
                return false;
            slot->local_ok = !slot->remove_snapshot || slot->remove_snapshot();
            return true;
        case ToolFacetDeliveryAction::acknowledge:
            return slot->phase.acknowledge();
        }
        return false;
    }
    bool finish(bool ok) const noexcept {
        ok = ok && slot->local_ok;
        return slot->phase.complete(ok) && ok;
    }
    bool settle(ToolFacetDeliveryAction action) const noexcept {
        if (!begin(action))
            return false;
        return finish(state->settle_delivery(slot->token, action));
    }

  private:
    // The final callback can disappear while an accepted commit is still
    // running. Its job owns a pin until the actual receipt has been reduced.
    // Probe a copy of the generated relation before handing the real pin to
    // the same dispatcher as an explicit terminal action.
    void settle_abandoned() const noexcept {
        if (slot->phase.state() == execution::ToolDelivery::State::Settled)
            return;
        auto probe = slot->phase;
        auto action = ToolFacetDeliveryAction::abort;
        if (!probe.abort()) {
            if (!probe.acknowledge()) {
                std::fputs("native tool delivery lost its in-flight job\n", stderr);
                return;
            }
            action = ToolFacetDeliveryAction::acknowledge;
        }
        auto report = [action](bool ok) noexcept {
            if (!ok)
                std::fputs(action == ToolFacetDeliveryAction::abort
                               ? "abandoned tool delivery abort failed\n"
                               : "committed tool delivery acknowledgement failed\n",
                           stderr);
        };
        if (slot->submit)
            slot->submit(*this, action, report);
        else
            report(settle(action));
    }
    friend struct InvocationPin;
    DeliveryPin(FacetAccess access, std::uint64_t id, std::string token,
                std::function<bool()> check, std::function<bool()> remove) noexcept
        : state(transfer::move(access)), generation(id),
          slot(state->reserve(transfer::move(token), transfer::move(check),
                              transfer::move(remove))) {
        retain();
    }
    void retain() noexcept {
        if (!state || !generation)
            return;
        ++slot->refs;
        state->retain_delivery(generation);
    }
};
DeliveryPin InvocationPin::delivery(std::string token, std::function<bool()> check,
                                    std::function<bool()> remove) const noexcept {
    return DeliveryPin(state, generation, transfer::move(token), transfer::move(check),
                       transfer::move(remove));
}

} // namespace

ToolCallResult with_snapshot(ToolCallResult result, execution::snapshots::Ref ref) {
    attach_spill(&result, transfer::move(ref));
    return result;
}

std::variant<ToolFacetManifest, std::string> NativeToolHostOptions::describe() const noexcept {
    if (facet)
        return facet->describe();
    ToolFacetManifest manifest;
    manifest.catalog.generation = manifest.generation;
    manifest.dispatch.generation = manifest.generation;
    manifest.catalog.domains.assign("[]");
    return manifest;
}

struct NativeToolExecutionHost::Impl {
    uv_loop_t* loop_ = nullptr;
    ThreadAffinity owner_;
    std::uint64_t generation_{};
    std::unordered_set<std::string> parallel_;
    std::vector<NativeToolSpec> native_specs_;
    std::unordered_map<std::string, std::string> frozen_bindings_;
    static std::variant<std::unique_ptr<Impl>, ToolHostError> assemble(ToolFacetManifest,
                                                                       NativeToolHostOptions, bool);
    std::unique_ptr<FacetState> facet_owner_;
    std::optional<execution::FrozenSurface> surface_;
    std::optional<execution::DispatchIndex> dispatch_;
    std::optional<execution::DiscoveryCatalog> catalog_;
    std::optional<execution::search::Index> rank_;
    execution::search::Words ranked_;
    ir::ToolBatch frozen_tools_{};
    prompt::ToolGuidance guidance_;
    std::unordered_map<std::string, NativeOperation> native_handlers_; // alias -> handler
    std::size_t direct_count_ = 0;
    std::size_t indirect_count_ = 0;
    std::size_t max_inline_chars_ = execution::default_inline_chars;
    std::string snapshot_root_;
    bool discovery_builtins_ = false;
    bool snapshot_reader_builtin_ = false;
    bool resident_management_ = false;
    bool service_deadline_ = false;
    std::vector<std::string> deadline_writes_;
    std::vector<std::string> manageable_;
    BindRecall bind_recall_;
    std::function<memory::mutation::Binding()> bind_mutation_;
    std::vector<std::string> mutation_aliases_;
    struct TransformBinding {
        std::string canonical;
        TransformPolicy policy;
    };
    std::unordered_map<std::string, TransformBinding> transform_routes_;
    std::unordered_map<std::string, std::string> success_hints_;
    std::unordered_map<std::string, std::string> echo_tags_;
    std::unordered_map<std::string, ContentPurpose> context_purposes_;

    struct DeferredResult {
        uv_timer_t handle{};
        FacetAccess guard;
        std::function<void()> finish;
        DeferredResult(FacetAccess state, std::function<void()> action)
            : guard(transfer::move(state)), finish(transfer::move(action)) {}
        int open(uv_loop_t* loop) noexcept {
            auto code = uv_timer_init(loop, &handle);
            if (!code)
                uv_handle_set_data(interop::uv_handle(&handle), this);
            return code;
        }
        static void retire(uv_handle_t* raw) noexcept {
            auto* job = static_cast<DeferredResult*>(raw->data);
            auto state = job->guard;
            {
                std::unique_ptr<DeferredResult> retired(job);
            }
            state->complete();
        }
    };

    // The reply port publishes only to the mailbox. It cannot mutate the
    // loop's admission ledger, or touch the worker's still-live input.
    template <class Job, class Result> struct Completion {
        uv_async_t async{};
        std::optional<Result> receipt;
        detail::ToolCompletion join;
        // The worker can only report its two arrivals. ToolCompletion
        // synchronizes the single receipt writer with take() on the loop.
        class Publisher final {
            Completion* const owner_;

          public:
            explicit Publisher(Completion* owner) noexcept : owner_(owner) {}
            Publisher(Publisher const&) = delete;
            void replied(Result value) const noexcept {
                owner_->replied(transfer::move(value));
            }
            void submitted() const noexcept {
                owner_->submitted();
            }
        } publisher{this};
        using Signal = lease::access::shared_access<Publisher const, lease::access::shared>;
        Signal signal = lease::access::make_ro<lease::access::shared>(std::as_const(publisher));

        int open(uv_loop_t* loop, uv_async_cb cb) noexcept {
            auto code = uv_async_init(loop, &async, cb);
            if (!code)
                uv_handle_set_data(interop::uv_handle(&async), static_cast<Job*>(this));
            return code;
        }
        void wake(detail::ToolCompletion::Arrival step) noexcept {
            using Arrival = detail::ToolCompletion::Arrival;
            if (step == Arrival::waiting)
                return;
            if (step == Arrival::duplicate) {
                std::fputs("Native tool duplicate completion arrival\n", stderr);
                return;
            }
            if (auto code = uv_async_send(&async))
                stdio::line(stderr, {"Native tool wake failed (", std::to_string(code), ")"});
            if (!join.send_returned())
                std::fputs("Native tool invalid wake state\n", stderr);
        }
        void replied(Result result) noexcept {
            receipt.emplace(transfer::move(result));
            wake(join.replied());
        }
        void submitted() noexcept {
            wake(join.submitted());
        }
        bool ready() noexcept {
            // libuv may call us before the sender returns. Keep the handle live.
            if (join.ready())
                return true;
            if (auto code = uv_async_send(&async))
                stdio::line(stderr, {"Native tool wake retry failed (", std::to_string(code), ")"});
            return false;
        }
        Result take() noexcept {
            return std::exchange(receipt, std::nullopt).value();
        }
        struct Reply final {
            std::optional<Signal> port;
            explicit Reply(Signal signal) noexcept : port(transfer::move(signal)) {}
            void finish(Result result) noexcept {
                if (!port)
                    return;
                auto signal = std::exchange(port, std::nullopt).value();
                signal->replied(transfer::move(result));
            }
            ~Reply() {
                if (!port)
                    return;
                if constexpr (std::is_same_v<Result, int>)
                    finish(-1);
                else if constexpr (std::is_same_v<Result, ToolBindingOutcome>)
                    finish(std::string("tool binding completion missing"));
                else if constexpr (std::is_same_v<Result, ToolFacetInvokeReply>) {
                    Result failed;
                    failed.diagnostic.assign("tool completion missing or malformed");
                    finish(transfer::move(failed));
                } else
                    finish({});
            }
        };
    };
    struct DeliveryJob final : Completion<DeliveryJob, int> {
        DeliveryPin custody;
        DeliveryDone done;
        explicit DeliveryJob(DeliveryPin pin) : custody(transfer::move(pin)) {}
        static void submit(uv_loop_t* loop, DeliveryPin custody, ToolFacetDeliveryAction action,
                           DeliveryDone done) noexcept {
            if (!custody.begin(action))
                return done(false);
            auto job = storage::try_owner<DeliveryJob>(custody);
            if (!job)
                return done(custody.finish(false));
            if (job->open(loop, [](uv_async_t* handle) {
                    auto* self = static_cast<DeliveryJob*>(handle->data);
                    if (!self->ready())
                        return;
                    auto finish = std::exchange(self->done, {});
                    uv_close(interop::uv_handle(handle), [](uv_handle_t* closed) {
                        std::unique_ptr<DeliveryJob> retired(
                            static_cast<DeliveryJob*>(closed->data));
                    });
                    finish(self->custody.finish(self->take() == 0));
                }))
                return done(custody.finish(false));
            lease::access::make_rw(job->done).assign(transfer::move(done));
            auto state = custody.state;
            auto* pending = job.release();
            auto signal = pending->signal;
            flux_foundry::task_wrapper_sbo task{ff_static::bind_once(
                [state, signal, action](auto token) noexcept {
                    auto port = port::create<port::Completion<int>, Reply>(signal);
                    if (!port)
                        signal->replied(-1);
                    else
                        state->start_delivery(std::exchange(token, {}), action,
                                              transfer::move(port));
                    signal->submitted();
                },
                custody.slot->token)};
            if (!state->submit(transfer::move(task))) {
                signal->replied(-1);
                signal->submitted();
            }
        }
    };

    struct FacetWorkJob : Completion<FacetWorkJob, ToolFacetInvokeReply> {
        InvocationPin admission;
        struct Input {
            ToolFacetInvokeRequest request;
            std::optional<recall_tool::Work> recall;
            std::optional<mutation_tool::Work> mutation;
            void run(FacetAccess state, Signal signal) noexcept {
                if (mutation)
                    return signal->replied(mutation->execute());
                if (!recall && !state->mounted())
                    return signal->replied(ToolFacetInvokeReply{});
                auto port = port::create<port::Completion<ToolFacetInvokeReply>, Reply>(signal);
                if (!port) {
                    ToolFacetInvokeReply failed;
                    failed.diagnostic.assign("tool completion allocation failed");
                    return signal->replied(transfer::move(failed));
                }
                if (recall)
                    return state->recall(std::exchange(recall, std::nullopt).value(),
                                         transfer::move(port));
                // Keep the request for a possible transform on the owner loop.
                state->invoke(request, transfer::move(port));
            }
        } input;
        std::optional<history::ToolSuccessHint> success_hint;
        std::string echo_tag;
        ContentPurpose context_purpose = ContentPurpose::tool_output;
        std::optional<TransformPolicy> transform_policy;
        ToolCallRequest original;
        std::size_t max_inline_chars = execution::default_inline_chars;
        std::string snapshot_root;
        std::function<void(ToolCallOutcome)> finish;
        using Manager = std::optional<lease::access::shared_access<Management const>>;
        Manager management;
        static NativeToolDone wrap(bool watch, Manager management, NativeToolDone done) {
            if (!watch)
                return done;
            // Even a lost reply must re-read the ledger after a durable write.
            return [port = *management, finish = transfer::move(done)](ToolCallOutcome outcome) {
                port->after_deadline_write();
                finish(transfer::move(outcome));
            };
        }
        FacetWorkJob(FacetAccess state, Input work, ToolCallRequest source,
                     std::function<void(ToolCallOutcome)> done, Manager port)
            : admission(transfer::move(state), work.request.generation),
              input(transfer::move(work)), original(transfer::move(source)),
              finish(transfer::move(done)), management(transfer::move(port)) {}
        static void retire(uv_handle_t* raw) noexcept {
            std::unique_ptr<FacetWorkJob> retired(static_cast<FacetWorkJob*>(raw->data));
        }
    };

    Enqueue schedule_deferred(std::function<void(ToolCallOutcome)> finish,
                              ToolCallOutcome outcome) noexcept {
        return defer(ff_static::bind_once(
            [finish = transfer::move(finish), limit = max_inline_chars_,
             root = snapshot_root_](auto outcome) {
                // Local failures are metadata. Snapshot pages have already been
                // bounded before encoding, and must never spill into another snapshot.
                if (auto* result = std::get_if<ToolCallResult>(&outcome);
                    result && result->result.value.ok &&
                    result->result.value.name != "read_result_snapshot")
                    budget_receipt(result, limit, root, ContentPurpose::tool_output);
                if (finish)
                    finish(std::exchange(outcome, {}));
            },
            transfer::move(outcome)));
    }
    Enqueue defer(std::function<void()> action) noexcept {
        auto job = storage::try_owner<DeferredResult>(facet_owner_->access, transfer::move(action));
        if (!job)
            return Enqueue::full;
        if (!facet_owner_->calls.try_acquire())
            return Enqueue::closed;
        if (job->open(loop_)) {
            facet_owner_->access->complete();
            return Enqueue::full;
        }
        auto* pending = job.release();
        if (uv_timer_start(
                &pending->handle,
                [](uv_timer_t* handle) {
                    auto* self = static_cast<DeferredResult*>(handle->data);
                    auto cb = std::exchange(self->finish, {});
                    bool live = self->guard->alive();
                    uv_close(interop::uv_handle(handle), DeferredResult::retire);
                    if (live && cb)
                        cb();
                },
                0, 0)) {
            uv_close(interop::uv_handle(&pending->handle), DeferredResult::retire);
            return Enqueue::full;
        }
        return Enqueue::queued;
    }

    ToolCallOutcome handle_search_tools(ToolCallRequest req) const {
        if (!catalog_)
            return make_error_result({req.call_id, req.tool_name}, "unavailable",
                                     "discovery catalog unavailable");
        execution::CatalogQuery query;
        std::string raw_query;
        std::size_t limit = 3;
        bool explicit_limit = false;
        auto invalid = [](ResultLabel label, std::string detail) {
            return make_error_result(transfer::move(label), "invalid_arguments",
                                     "search_tools: " + transfer::move(detail));
        };
        for (auto [key, value] : req.arguments.items()) {
            if (key == "limit" || key == "top_k") {
                if (!value.is_number_integer() || value < 1 || value > 5)
                    return invalid({req.call_id, req.tool_name},
                                   std::string(key) + " must be an integer from 1 to 5");
                if (key == "top_k" || !req.arguments.contains("top_k"))
                    limit = value.get<std::size_t>();
                explicit_limit = true;
            } else if (key == "facets") {
                if (!value.is_boolean())
                    return invalid({req.call_id, req.tool_name}, "facets must be a boolean");
            } else if (key == "tags") {
                if (!value.is_array())
                    return invalid({req.call_id, req.tool_name},
                                   "tags must be an array of strings");
                for (auto tag = value.cbegin(); tag != value.cend(); ++tag) {
                    if (!tag->is_string())
                        return invalid({req.call_id, req.tool_name},
                                       "tags must contain only strings");
                    auto filter = to_lower_ascii(trim_whitespace(tag->get<std::string>()));
                    if (!filter.empty())
                        query.tags.push_back(transfer::move(filter));
                }
            } else {
                if (key != "domain" && key != "query" && key != "family" && key != "module_name" &&
                    key != "module_id" && key != "namespace")
                    return invalid(
                        {req.call_id, req.tool_name},
                        "unexpected argument; accepted fields: query, domain, namespace, facets, family, module_name (or module_id), top_k (or limit), tags");
                if (!value.is_string())
                    return invalid({req.call_id, req.tool_name},
                                   std::string(key) + " must be a string");
                auto trimmed = trim_whitespace(value.get<std::string>());
                if (key == "query") {
                    raw_query.assign(transfer::move(trimmed));
                    query.lower_query.assign(to_lower_ascii(raw_query));
                    continue;
                }
                auto text = to_lower_ascii(transfer::move(trimmed));
                if (key == "domain")
                    query.domain.assign(catalog_->search_owner(transfer::move(text)));
                else if (key == "family")
                    query.family.assign(transfer::move(text));
                else if (key == "module_name" || key == "module_id") {
                    if (req.arguments.contains("module_name") &&
                        req.arguments.contains("module_id"))
                        return invalid({req.call_id, req.tool_name},
                                       "specify only one of module_name and module_id");
                    query.module.assign(transfer::move(text));
                } else if (key == "namespace") {
                    if (text == "inspect" || text == "introspection")
                        query.name_space.assign("introspection");
                    else if (text == "action" || text == "operation")
                        query.name_space.assign("operation");
                    else
                        return invalid(
                            {req.call_id, req.tool_name},
                            "namespace must be inspect, action, introspection, or operation");
                }
            }
        }
        auto selected = catalog_->select(query);
        if (selected.code != execution::CatalogCode::ok)
            return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                     "discovery catalog selection failed");
        if (rank_)
            return handle_ranked_search(transfer::move(req), transfer::move(raw_query),
                                        transfer::move(query), transfer::move(selected), limit,
                                        explicit_limit);

        struct ScoredRow {
            int score;
            std::string alias;
            ir::Json payload;
            auto order() const noexcept {
                return std::pair{-static_cast<std::int64_t>(score), std::string_view(alias)};
            }
        };
        std::vector<ScoredRow> matches;
        matches.reserve(selected.selected.size());
        for (auto alias = selected.selected.cbegin(); alias != selected.selected.cend(); ++alias) {
            auto raw_search =
                catalog_->payload(*alias, static_cast<int>(execution::CatalogView::search));
            if (raw_search.code != execution::CatalogCode::ok)
                return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                         "missing discovery payload");
            auto parsed = ir::parse_json(raw_search.value);
            if (!std::holds_alternative<ir::Json>(parsed) ||
                !std::get<ir::Json>(parsed).is_object())
                return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                         "invalid discovery payload");
            auto entry = std::get<ir::Json>(transfer::move(parsed));
            int score = 1;
            if (!query.lower_query.empty()) {
                auto lower_alias = to_lower_ascii(*alias);
                auto lower_blob = to_lower_ascii(raw_search.value);
                if (lower_alias == query.lower_query)
                    score = 100;
                else if (lower_alias.find(query.lower_query) != std::string::npos)
                    score = 50;
                else if (lower_blob.find(query.lower_query) != std::string::npos)
                    score = 20;
                else
                    continue;
            }
            matches.push_back({score, *alias, transfer::move(entry)});
        }
        std::ranges::sort(matches, {}, &ScoredRow::order);
        std::optional<ir::Json> facets;
        if (req.arguments.value("facets", false)) {
            std::vector<std::string> aliases;
            for (auto match = matches.cbegin(); match != matches.cend(); ++match)
                aliases.push_back(match->alias);
            auto counts = catalog_->facets(transfer::move(aliases));
            if (counts.code != execution::CatalogCode::ok)
                return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                         "missing search facet record");
            facets.emplace(facet_payload(transfer::move(counts)));
        }
        if (matches.size() > limit)
            matches.resize(limit);
        ir::Json tools_arr = ir::Json::array();
        for (auto item = matches.begin(); item != matches.end(); ++item)
            tools_arr.push_back(std::exchange(item->payload, {}));
        ir::Json domains_arr = ir::Json::array();
        for (auto d = selected.domains.cbegin(); d != selected.domains.cend(); ++d)
            domains_arr.push_back(*d);
        bool const missed = tools_arr.empty();
        ir::Json result = {{"ok", true},
                           {"count", tools_arr.size()},
                           {"tools", transfer::move(tools_arr)},
                           {"domains", transfer::move(domains_arr)}};
        if (facets)
            wire_json::put(&result, "facets", *transfer::move(facets));
        if (missed && !req.arguments.empty())
            wire_json::put(&result, "guidance", search_miss_guidance);
        return make_ok_result({req.call_id, req.tool_name}, transfer::move(result));
    }

    // Legacy semantic rank over the facet's search records. The catalog's
    // selection is the visibility set; only tools with a rank record are ranked.
    ToolCallOutcome handle_ranked_search(ToolCallRequest const req, std::string const raw_query,
                                         execution::CatalogQuery const query,
                                         execution::CatalogSelection const selected,
                                         std::size_t limit, bool explicit_limit) const {
        auto rank_scope = [this, input = &raw_query,
                           filters = &query](execution::search::Words visible) {
            std::erase_if(visible, [this](std::string_view alias) {
                return !std::binary_search(ranked_.begin(), ranked_.end(), alias);
            });
            execution::search::Query terms{*input,
                                           filters->lower_query,
                                           filters->domain,
                                           intent_terms(filters->domain),
                                           intent_terms(*input),
                                           transfer::move(visible)};
            if (!filters->domain.empty())
                return rank_->domain(transfer::move(terms));
            auto plan = rank_->keywords(terms);
            if (plan.code != execution::CatalogCode::ok || !plan.rows.empty() || input->empty())
                return plan;
            auto purpose = rank_->domain(transfer::move(terms));
            if (purpose.code != execution::CatalogCode::ok || !purpose.rows.empty())
                return purpose;
            return plan;
        };
        auto eligible_count = [explicit_limit](auto const* rows) -> std::size_t {
            if (explicit_limit || rows->empty() || rows->front().tier < 3)
                return rows->size();
            auto best = rows->front().score;
            std::size_t count = 0;
            for (auto row = rows->cbegin(); row != rows->cend(); ++row)
                if (row->score == best)
                    ++count;
            return count;
        };
        auto plan = rank_scope(selected.selected);
        if (plan.code != execution::CatalogCode::ok)
            return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                     "search rank rejected the query");
        auto const total = plan.rows.size();
        auto const eligible = eligible_count(&plan.rows);
        bool alternate = false;
        if (!total && plan.suggestions.empty() && !query.name_space.empty() && !raw_query.empty()) {
            auto retry = query;
            retry.name_space.assign(query.name_space == "operation" ? "introspection"
                                                                    : "operation");
            auto other = catalog_->select(transfer::move(retry));
            if (other.code != execution::CatalogCode::ok)
                return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                         "alternate namespace unavailable");
            auto candidates = rank_scope(transfer::move(other).selected);
            if (candidates.code != execution::CatalogCode::ok)
                return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                         "alternate namespace ranking failed");
            if (!candidates.rows.empty()) {
                candidates.rows.resize(eligible_count(&candidates.rows));
                lease::access::make_rw(plan.suggestions).assign(transfer::move(candidates).rows);
                alternate = true;
            }
        }
        auto contract = [this](auto const* row) -> std::optional<ir::Json> {
            auto raw =
                catalog_->payload(row->alias, static_cast<int>(execution::CatalogView::search));
            if (raw.code != execution::CatalogCode::ok)
                return {};
            auto parsed = ir::parse_json(raw.value);
            if (!std::holds_alternative<ir::Json>(parsed) ||
                !std::get<ir::Json>(parsed).is_object())
                return {};
            auto entry = std::get<ir::Json>(transfer::move(parsed));
            if (row->show_evidence) {
                wire_json::put(&entry, "matched_terms", row->matched);
                wire_json::put(&entry, "unmatched_terms", row->unmatched);
            }
            return entry;
        };
        auto hits = ir::Json::array();
        for (auto row = plan.rows.cbegin(); row != plan.rows.cend(); ++row) {
            if (hits.size() == std::min(eligible, limit))
                break;
            auto hit = contract(&*row);
            if (!hit)
                return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                         "invalid discovery payload");
            hits.push_back(*transfer::move(hit));
        }
        auto filters = ir::Json::object();
        if (!query.domain.empty())
            wire_json::put(&filters, "domain", query.domain);
        if (!query.lower_query.empty())
            wire_json::put(&filters, "query", query.lower_query);
        if (!query.name_space.empty())
            wire_json::put(&filters, "namespace", query.name_space);
        if (!query.family.empty())
            wire_json::put(&filters, "family", query.family);
        if (!query.module.empty())
            wire_json::put(&filters, "module_id", query.module);
        if (!query.tags.empty()) {
            auto tags = query.tags;
            execution::search::normalize(&tags);
            wire_json::put(&filters, "tags", transfer::move(tags));
        }
        ir::Json result = {{"applied_filters", transfer::move(filters)},
                           {"returned_count", hits.size()},
                           {"hits", transfer::move(hits)},
                           {"total_count", total},
                           {"omitted_weaker_count", total - eligible},
                           {"truncated", eligible > limit},
                           {"top_k", limit}};
        if (!total && !plan.suggestions.empty()) {
            auto suggestions = ir::Json::array();
            for (auto row = plan.suggestions.cbegin(); row != plan.suggestions.cend(); ++row) {
                if (suggestions.size() == std::min<std::size_t>(limit, 3))
                    break;
                auto suggested = contract(&*row);
                if (!suggested)
                    return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                             "invalid discovery suggestion");
                ir::Json candidate = {{"contract", *transfer::move(suggested)}};
                if (alternate && !row->show_evidence) {
                    wire_json::put(&candidate, "matched_terms", ir::Json::array());
                    wire_json::put(&candidate, "unmatched_terms", ir::Json::array());
                }
                suggestions.push_back(transfer::move(candidate));
            }
            wire_json::put(&result, "suggestions", transfer::move(suggestions));
        }
        if (req.arguments.value("facets", false)) {
            std::vector<std::string> aliases;
            for (auto row = plan.rows.cbegin(); row != plan.rows.cend(); ++row)
                aliases.push_back(row->alias);
            auto counts = catalog_->facets(transfer::move(aliases));
            if (counts.code != execution::CatalogCode::ok)
                return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                         "missing search facet record");
            wire_json::put(&result, "facets", facet_payload(transfer::move(counts)));
        }
        if (req.arguments.empty()) {
            wire_json::put(&result, "available_domains", selected.domains);
            wire_json::put(
                &result, "usage_hint",
                selected.domains.empty()
                    ? "No domains are currently available."
                    : "Pass a domain alone to browse its directory, or omit the domain and search by query.");
            return make_ok_result({req.call_id, req.tool_name}, transfer::move(result));
        }
        std::string hint;
        if (alternate) {
            hint.assign(
                "No hits in namespace=" + query.name_space +
                ". Suggestions keep all other filters. Ignore them if the namespace is required.");
        } else if (!query.domain.empty() &&
                   !std::binary_search(selected.domains.begin(), selected.domains.end(),
                                       query.domain)) {
            wire_json::put(&result, "available_domains", selected.domains);
            hint.assign(
                "Unknown or unavailable domain. No other bucket was searched. Choose an available domain or omit the filter.");
        } else if (!total && !query.domain.empty() && plan.suggestions.empty() &&
                   !selected.selected.empty()) {
            auto directory = ir::Json::array();
            for (auto alias = selected.selected.cbegin(); alias != selected.selected.cend();
                 ++alias) {
                if (!std::binary_search(ranked_.begin(), ranked_.end(), *alias))
                    continue;
                auto raw =
                    catalog_->payload(*alias, static_cast<int>(execution::CatalogView::search));
                if (raw.code != execution::CatalogCode::ok)
                    return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                             "missing directory entry");
                auto parsed = ir::parse_json(raw.value);
                if (!std::holds_alternative<ir::Json>(parsed) ||
                    !std::get<ir::Json>(parsed).is_object())
                    return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                             "invalid directory entry");
                auto entry = std::get<ir::Json>(transfer::move(parsed));
                auto key = entry.contains("purpose") ? "purpose" : "summary";
                if (entry.contains(key) && !entry[key].is_string())
                    return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                             "invalid directory purpose");
                auto purpose = entry.value(key, std::string{});
                ir::Json item = {{"alias", *alias}};
                if (execution::catalog_text_detail::scalar_count(purpose) > 160) {
                    auto prefix = execution::catalog_text_detail::prefix(purpose, 159);
                    auto [start, length] = utf8::trim_extent(prefix);
                    purpose.resize(start + length);
                    purpose += "…";
                    wire_json::put(&item, "purpose_truncated", true);
                }
                wire_json::put(&item, "purpose", transfer::move(purpose));
                directory.push_back(transfer::move(item));
            }
            wire_json::put(&result, "directory",
                           {{"domain", query.domain},
                            {"total_count", directory.size()},
                            {"tools", transfer::move(directory)}});
            hint.assign(raw_query.empty()
                            ? "Domain directory requested."
                            : "Directory entries are navigation only. No positive query evidence.");
            hint +=
                " Use man_tool for a plausible alias or query this domain. For a spilled snapshot_id use read_result_snapshot. Use read_file only for a file path.";
        } else if (!total && !plan.suggestions.empty()) {
            hint.assign(
                query.domain.empty()
                    ? "No exact match. Check suggestions and unmatched terms against the task."
                    : "Spelling-recovery candidates include full contracts. Verify the original request before invoking. Unmatched words do not establish supported features.");
        } else if (!total)
            hint.assign(search_miss_guidance);
        else if (!query.domain.empty())
            hint.assign("Check unmatched terms and the contract before invoking a match.");
        if (!total && !alternate && query.domain.empty()) {
            wire_json::put(&result, "available_domains", selected.domains);
            if (!plan.query_matches.empty()) {
                auto counts = catalog_->facets(transfer::move(plan).query_matches);
                if (counts.code != execution::CatalogCode::ok)
                    return make_error_result({req.call_id, req.tool_name}, "catalog_error",
                                             "missing filter suggestion");
                wire_json::put(&result, "filter_suggestions",
                               facet_payload(transfer::move(counts)));
                hint.assign(
                    "The supplied filters exclude matching tools. Check filter_suggestions.");
            }
            hint +=
                " Choose a domain from available_domains and pass domain alone to browse its directory.";
        }
        if (!total && !alternate && !result.contains("directory"))
            hint +=
                " If rephrasing, corrected filters and the relevant directory still yield no suitable tool, report possible unavailability and uncertainty. Stop repeating discovery.";
        if (!hint.empty())
            wire_json::put(&result, "usage_hint", transfer::move(hint));
        return make_ok_result({req.call_id, req.tool_name}, transfer::move(result));
    }

    ToolCallOutcome handle_man_tool(ToolCallRequest const req) const {
        if (!catalog_)
            return make_error_result({req.call_id, req.tool_name}, "unavailable",
                                     "discovery catalog unavailable");
        const auto key = req.arguments.contains("alias") ? "alias" : "name";
        auto selection = req.arguments.find("view");
        bool const specified = selection != req.arguments.end();
        if (specified && *selection != "input" && *selection != "output" && *selection != "full")
            return make_error_result({req.call_id, req.tool_name}, "invalid_arguments",
                                     "man_tool view must be input, output or full");
        if (!req.arguments.contains(key))
            return make_error_result({req.call_id, req.tool_name}, "invalid_arguments",
                                     "man_tool name is required");
        if (req.arguments.contains("name") && req.arguments.contains("alias"))
            return make_error_result({req.call_id, req.tool_name}, "invalid_arguments",
                                     "man_tool: specify only one of name and alias");
        if (!req.arguments[key].is_string())
            return make_error_result({req.call_id, req.tool_name}, "invalid_arguments",
                                     std::string("man_tool ") + key + " must be a string");
        if (req.arguments.size() != (specified ? 2u : 1u))
            return make_error_result(
                {req.call_id, req.tool_name}, "invalid_arguments",
                "man_tool: unexpected argument; accepted fields: name (or alias), view");
        auto alias = trim_whitespace(req.arguments[key].get<std::string>());
        if (alias.empty())
            return make_error_result({req.call_id, req.tool_name}, "invalid_arguments",
                                     std::string("man_tool ") + key + " must not be blank");
        auto project = [label = ResultLabel{req.call_id, req.tool_name}, selection, specified,
                        name = alias](ir::Json contract) -> ToolCallOutcome {
            if (!contract.is_object())
                return make_error_result(label, "invalid_contract", "invalid tool contract");
            if (!specified || *selection == "input")
                contract.erase("output_schema");
            else {
                if (!contract.contains("output_schema"))
                    return make_error_result(label, "unavailable",
                                             "No output schema was published for this tool.");
                if (*selection == "output")
                    contract.erase("input_schema");
            }
            return make_ok_result(
                label, {{"ok", true}, {"alias", name}, {"contract", transfer::move(contract)}});
        };
        // Discovery builtins are frozen on the wire but have no provider dispatch row.
        if (alias == "search_tools" || alias == "man_tool" || alias == "call_tool" ||
            (snapshot_reader_builtin_ && alias == "read_result_snapshot")) {
            auto defs = ir::tool_definitions(&frozen_tools_);
            auto def = std::ranges::find(defs, alias, &ir::ToolDefinition::name);
            if (def != defs.end())
                return project({{"alias", alias},
                                {"description", def->description},
                                {"input_schema", def->input_schema}});
        }
        auto raw = catalog_->payload(alias, static_cast<int>(execution::CatalogView::contract));
        if (raw.code != execution::CatalogCode::ok) {
            return make_error_result({req.call_id, req.tool_name}, "unknown_tool",
                                     "unknown tool alias: " + alias);
        }
        auto parsed = ir::parse_json(raw.value);
        if (!std::holds_alternative<ir::Json>(parsed))
            return make_error_result({req.call_id, req.tool_name}, "invalid_contract",
                                     "corrupt tool contract payload");
        return project(std::get<ir::Json>(transfer::move(parsed)));
    }

    ToolCallOutcome handle_read_snapshot(ToolCallRequest const req) const {
        auto invalid = [](ResultLabel label, std::string detail) {
            return make_error_result(transfer::move(label), "invalid_arguments",
                                     "read_result_snapshot: " + transfer::move(detail));
        };
        for (auto [key, value] : req.arguments.items())
            if (key != "snapshot_id" && key != "offset" && key != "limit")
                return invalid({req.call_id, req.tool_name},
                               "unexpected argument; accepted fields: snapshot_id, offset, limit");
        if (!req.arguments.contains("snapshot_id"))
            return invalid({req.call_id, req.tool_name}, "snapshot_id is required");
        if (!req.arguments["snapshot_id"].is_string())
            return invalid({req.call_id, req.tool_name}, "snapshot_id must be a string");
        auto id = trim_whitespace(req.arguments["snapshot_id"].get<std::string>());
        if (!valid_snapshot_id(id))
            return make_error_result(
                {req.call_id, req.tool_name}, "invalid_snapshot_id",
                "read_result_snapshot: snapshot_id must be 1..96 ASCII letters, digits, hyphens or underscores");
        std::size_t offset = 0;
        std::size_t limit = 4096;
        auto read_integer = [args = &req.arguments](char const* key, std::uint64_t maximum,
                                                    std::size_t* target, bool positive) {
            auto found = args->find(key);
            if (found == args->end())
                return true;
            if (!found->is_number_integer())
                return false;
            std::uint64_t value;
            if (found->is_number_unsigned())
                value = found->get<std::uint64_t>();
            else {
                auto signed_value = found->get<std::int64_t>();
                if (signed_value < 0)
                    return false;
                value = static_cast<std::uint64_t>(signed_value);
            }
            if (value > maximum || (positive && value == 0))
                return false;
            *target = static_cast<std::size_t>(value);
            return true;
        };
        if (!read_integer("offset", std::numeric_limits<std::size_t>::max(), &offset, false))
            return invalid({req.call_id, req.tool_name},
                           "offset must be a nonnegative integer within the native size range");
        if (!read_integer("limit", 32768, &limit, true))
            return invalid({req.call_id, req.tool_name},
                           "limit must be an integer from 1 to 32768");

        if (snapshot_root_.empty())
            return make_error_result({req.call_id, req.tool_name}, "unavailable",
                                     "result snapshot storage unavailable", "inspect_storage");
        auto path = (std::filesystem::path(snapshot_root_) / (id + ".txt")).string();
        int fd = ::pal::native_v1::posix::open_file(path.c_str(),
                                                    O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0 && errno != ENOENT)
            return make_error_result({req.call_id, req.tool_name}, "io_error",
                                     snapshot_io_reason("open", errno), "inspect_storage");
        if (fd < 0)
            return make_error_result({req.call_id, req.tool_name}, "not_found",
                                     "snapshot not found: " + id);
        struct stat st{};
        if (::fstat(fd, &st) != 0) {
            const auto error = errno;
            ::close(fd);
            return make_error_result({req.call_id, req.tool_name}, "io_error",
                                     snapshot_io_reason("stat", error), "inspect_storage");
        }
        if (!S_ISREG(st.st_mode) || st.st_size < 0) {
            ::close(fd);
            return make_error_result({req.call_id, req.tool_name}, "io_error",
                                     "snapshot is not a readable regular file", "inspect_storage");
        }
        const auto total = static_cast<std::size_t>(st.st_size);
        std::string chunk;
        if (offset < total) {
            // Look ahead by at most one scalar to validate a split character without charging it to this page.
            auto to_read = std::min(limit + 3, total - offset);
            chunk.resize(to_read);
            if (::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0) {
                const auto error = errno;
                ::close(fd);
                return make_error_result({req.call_id, req.tool_name}, "io_error",
                                         snapshot_io_reason("seek", error), "inspect_storage");
            }
            std::size_t got_total = 0;
            while (got_total < to_read) {
                ssize_t n = ::read(fd, chunk.data() + got_total, to_read - got_total);
                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0) {
                    const auto error = errno;
                    ::close(fd);
                    return make_error_result(
                        {req.call_id, req.tool_name}, "io_error",
                        n == 0 ? "snapshot ended before the requested range was read"
                               : snapshot_io_reason("read", error),
                        "inspect_storage");
                }
                got_total += static_cast<std::size_t>(n);
            }
        }
        ::close(fd);
        if (!chunk.empty()) {
            if (utf8::continuation_byte(chunk.front()))
                return make_error_result({req.call_id, req.tool_name}, "invalid_utf8_boundary",
                                         "offset must start a UTF-8 character");
            auto end = utf8::prefix_end(chunk, std::min(limit, chunk.size()));
            auto checked = utf8::suffix_begin(chunk, std::min(limit, chunk.size()));
            if (!ir::valid_utf8(std::string_view(chunk).substr(0, checked)))
                return make_error_result({req.call_id, req.tool_name}, "invalid_snapshot_encoding",
                                         "snapshot contains invalid UTF-8", "inspect_storage");
            if (!end)
                return make_error_result(
                    {req.call_id, req.tool_name}, "invalid_utf8_boundary",
                    "increase limit to at least 4 bytes to read a UTF-8 character");
            if (max_inline_chars_)
                end = execution::prefix_bytes(std::string_view(chunk).substr(0, end),
                                              max_inline_chars_);
            chunk.resize(end);
        }
        return make_ok_result({req.call_id, req.tool_name},
                              {{"ok", true},
                               {"snapshot_id", id},
                               {"offset", offset},
                               {"bytes_read", chunk.size()},
                               {"total_bytes", total},
                               {"eof", offset + chunk.size() >= total},
                               {"content", transfer::move(chunk)}});
    }

    Enqueue
    dispatch_facet_call(ToolCallRequest req, std::string alias, std::string canonical,
                        std::string args_json, std::string mode,
                        std::function<void(ToolCallOutcome)> finish,
                        std::optional<lease::access::shared_access<Management const>> management,
                        std::uint64_t resumed_generation) noexcept {
        if (!facet_owner_ || !facet_owner_->facet) {
            return schedule_deferred(
                transfer::move(finish),
                make_error_result({req.call_id, req.tool_name}, "unavailable",
                                  "no tool facet attached for alias: " + alias));
        }
        std::optional<recall_tool::Work> recall;
        std::optional<mutation_tool::Work> mutation;
        if (bind_recall_ && alias == "recall_memory") {
            auto decoded = recall_tool::decode(std::exchange(req.arguments, {}));
            if (auto* error = std::get_if<ir::Error>(&decoded))
                return schedule_deferred(
                    transfer::move(finish),
                    make_error_result({req.call_id, req.tool_name}, "invalid_arguments",
                                      "recall_memory: " + std::string(error->diagnostic),
                                      "correct_input", "builtin:memory"));
            auto input = std::get<memory::recall::Input>(transfer::move(decoded));
            auto binding = bind_recall_();
            if (!binding.operation || binding.provider.empty() ||
                (!input.provider.empty() && input.provider != binding.provider))
                return schedule_deferred(
                    transfer::move(finish),
                    make_error_result({req.call_id, req.tool_name}, "unavailable",
                                      "Requested memory provider is not mounted", "inspect_storage",
                                      "builtin:memory"));
            input.active_provider.assign(std::exchange(binding.provider, {}));
            auto query = memory::recall::prepare(transfer::move(input));
            if (!query)
                return schedule_deferred(transfer::move(finish),
                                         make_error_result({req.call_id, req.tool_name},
                                                           "invalid_arguments",
                                                           "Invalid recall_memory query",
                                                           "correct_input", "builtin:memory"));
            recall.emplace(transfer::move(binding).operation, *transfer::move(query));
        }
        if (bind_mutation_ &&
            std::ranges::find(mutation_aliases_, alias) != mutation_aliases_.end()) {
            if (req.call_id.empty() || req.turn_id.empty())
                return schedule_deferred(
                    transfer::move(finish),
                    make_error_result(
                        {req.call_id, req.tool_name}, "missing_execution_context",
                        alias +
                            ": the runtime did not supply a turn or call identifier. No write started.",
                        "do_not_retry", "builtin:memory"));
            auto prepared =
                mutation_tool::prepare(alias, std::exchange(req.arguments, {}),
                                       req.turn_id + ":" + req.call_id + ":" + canonical);
            if (auto* error = std::get_if<mutation_tool::InvalidArguments>(&prepared))
                return schedule_deferred(transfer::move(finish),
                                         make_error_result({req.call_id, req.tool_name},
                                                           "invalid_arguments",
                                                           alias + ": " + error->diagnostic,
                                                           "correct_input", "builtin:memory"));
            auto binding = bind_mutation_();
            if (!binding.operation || binding.provider.empty() || binding.generation.empty())
                return schedule_deferred(
                    transfer::move(finish),
                    make_error_result({req.call_id, req.tool_name}, "unavailable",
                                      "Memory provider is not ready for writes", "inspect_storage",
                                      "builtin:memory"));
            mutation.emplace(transfer::move(binding),
                             std::get<memory::mutation::Request>(transfer::move(prepared)));
        }
        if (!facet_owner_->calls.try_acquire())
            return Enqueue::closed;
        const auto generation = resumed_generation ? resumed_generation : generation_;
        auto watch_deadline = management && service_deadline_ &&
                              std::ranges::find(deadline_writes_, alias) != deadline_writes_.end();
        auto done = FacetWorkJob::wrap(watch_deadline, management, transfer::move(finish));
        ToolFacetInvokeRequest request{req.turn_id,
                                       req.call_id,
                                       transfer::move(alias),
                                       transfer::move(canonical),
                                       transfer::move(args_json),
                                       transfer::move(mode),
                                       req.round_index,
                                       req.position.index,
                                       req.position.count,
                                       std::exchange(req.transform, {}),
                                       generation};
        if (request.mode == "direct" && request.alias == "read_file" &&
            request.canonical == "op_file_read")
            request.source_hints.assign(ir::Json(std::exchange(req.following, {})).dump());
        auto job = storage::try_owner<FacetWorkJob>(
            facet_owner_->access,
            FacetWorkJob::Input{transfer::move(request), transfer::move(recall),
                                transfer::move(mutation)},
            transfer::move(req), transfer::move(done), transfer::move(management));
        if (!job) {
            facet_owner_->access->complete();
            return Enqueue::full;
        }
        // Own the cold-rendered body across reload. The history publication
        // alone decides eligibility, including other calls in this same batch.
        auto* call = &job->input.request;
        if (auto it = success_hints_.find(call->alias); it != success_hints_.end())
            job->success_hint.emplace(history::ToolSuccessHint{call->alias, it->second});
        if (auto it = context_purposes_.find(call->alias); it != context_purposes_.end())
            job->context_purpose = it->second;
        if (auto it = echo_tags_.find(call->alias); it != echo_tags_.end())
            job->echo_tag.assign(it->second);
        auto route = transform_routes_.find(call->alias);
        if (route != transform_routes_.end() && route->second.canonical == call->canonical &&
            call->mode == "indirect")
            job->transform_policy.emplace(route->second.policy);
        // Pin the invocation budget before handing ownership to the asynchronous facet.
        job->max_inline_chars = max_inline_chars_;
        if (call->mode == "direct" && call->alias == "run_shell" &&
            call->canonical == "op_exec_shell") {
            auto const* args = &job->original.arguments;
            auto requested = args->find("max_output_chars");
            job->max_inline_chars = requested != args->end() && requested->is_number_unsigned() &&
                                            requested->get<std::uint64_t>()
                                        ? execution::output_limit(requested->get<std::uint64_t>())
                                        : execution::shell_inline_chars;
        }
        job->snapshot_root.assign(snapshot_root_);
        if (job->open(loop_, [](uv_async_t* handle) {
                auto* self = static_cast<FacetWorkJob*>(handle->data);
                if (!self->ready())
                    return;
                auto cb = std::exchange(self->finish, {});
                const auto generation = self->admission.generation;
                auto original = std::exchange(self->original, {});
                auto reply = self->take();
                auto max_chars = self->max_inline_chars;
                if (reply.session_output_chars &&
                    self->input.request.alias == "read_shell_session" &&
                    self->input.request.canonical == "op_exec_session_read")
                    max_chars = execution::output_limit(*reply.session_output_chars);
                auto snap_root = std::exchange(self->snapshot_root, {});
                uv_close(interop::uv_handle(handle), FacetWorkJob::retire);
                // A physical invocation may have reserved a delivery even when
                // its consumer retired or its transport receipt failed. No L1
                // publication happened, so release that reservation on the owner.
                auto abort_unpublished = [self, handle, finish_port = &cb,
                                          token = &reply.delivery_token](
                                             Fault failure,
                                             std::optional<ToolCallResult> rejection) noexcept {
                    bool live = self->admission.state->alive();
                    auto finish = ff_static::bind_once(
                        [](NativeToolDone done, Fault error,
                           std::optional<ToolCallResult> rejection, bool released) {
                            if (released && done && rejection)
                                return done(std::exchange(rejection, std::nullopt).value());

                            if (!released)
                                error.diagnostic += "; unpublished delivery abort failed";
                            if (done)
                                done(transfer::move(error));
                            else if (!released)
                                std::fputs(
                                    "native tool delivery abort failed after consumer retirement\n",
                                    stderr);
                        },
                        live ? std::exchange(*finish_port, {}) : NativeToolDone{},
                        transfer::move(failure), transfer::move(rejection));
                    if (!*token || (*token)->empty())
                        return finish(true);
                    auto state = self->admission.state;
                    if (!state->asynchronous_delivery())
                        return finish(
                            state->settle_delivery(**token, ToolFacetDeliveryAction::abort));
                    DeliveryJob::submit(
                        handle->loop, self->admission.delivery(std::exchange(**token, {}), {}, {}),
                        ToolFacetDeliveryAction::abort, transfer::move(finish));
                };
                if (!self->admission.state->alive() || !cb)
                    return abort_unpublished(
                        {FaultKind::stale, Extent::uncertain, "tool consumer retired"}, {});
                if (!reply.transport_ok)
                    return abort_unpublished({FaultKind::transport, Extent::uncertain,
                                              reply.diagnostic.empty()
                                                  ? std::string("tool facet transport failure")
                                                  : std::exchange(reply.diagnostic, {})},
                                             {});
                if (reply.transform) {
                    if (!self->transform_policy || self->input.request.transform ||
                        reply.delivery_token || reply.receipt || !reply.captures.empty() ||
                        reply.ok || !reply.contexts.empty() || !reply.content.empty() ||
                        !reply.meta.empty() || !reply.structured_json.empty() ||
                        !reply.model_metadata_json.empty() || reply.finalization_required ||
                        reply.stop_after_batch) {
                        return abort_unpublished(
                            {FaultKind::schema, Extent::uncertain, "invalid tool transform"}, {});
                    }
                    if (!self->admission.state->suspend(std::exchange(self->input.request, {}))) {
                        cb(Fault{FaultKind::stale, Extent::not_applied,
                                 "tool transform no longer admissible"});
                        return;
                    }
                    auto transform = transfer::move(reply).transform.value();
                    cb(ToolTransform{std::exchange(transform.instruction, {}),
                                     transfer::move(transform).source, *self->transform_policy});
                    return;
                }
                if (reply.receipt && !reply.receipt->valid(reply.ok)) {
                    return abort_unpublished(
                        {FaultKind::schema, Extent::uncertain, "invalid tool receipt"}, {});
                }
                ToolCallResult out;
                if (reply.receipt)
                    out.receipt.emplace(*reply.receipt);
                if (!reply.ok && !out.receipt)
                    out.receipt.emplace(InvocationReceipt{InvocationKind::failed,
                                                          ir::Effect::unknown,
                                                          execution::Retry::reconcile_first});
                if (out.receipt)
                    out.result.value.effect.emplace(out.receipt->effect);
                out.result.value.call_id.assign(original.call_id);
                out.result.value.name.assign(original.tool_name);
                for (auto capture = reply.captures.begin(); capture != reply.captures.end();
                     ++capture) {
                    constexpr std::string_view hex = "0123456789abcdef";
                    if (snap_root.empty() || capture->id.size() != 32 ||
                        capture->id.find_first_not_of(hex) != std::string::npos ||
                        capture->digest.size() != 64 ||
                        capture->digest.find_first_not_of(hex) != std::string::npos ||
                        !reply.delivery_token || reply.delivery_token->empty() ||
                        read_range::any(out.result.value.snapshot_refs.cbegin(),
                                        out.result.value.snapshot_refs.cend(),
                                        [capture](auto const* prior) {
                                            return prior->snapshot_id == capture->id;
                                        })) {
                        return abort_unpublished(
                            {FaultKind::schema, Extent::uncertain, "invalid capture receipt"}, {});
                    }
                    auto path =
                        (std::filesystem::path(snap_root) / (capture->id + ".txt")).string();
                    out.result.value.snapshot_refs.push_back(
                        {std::exchange(capture->id, {}), transfer::move(path),
                         std::exchange(capture->digest, {}), capture->bytes, original.call_id,
                         std::exchange(capture->coverage, {})});
                }
                if (self->context_purpose == ContentPurpose::prompt_context) {
                    if (!reply.ok)
                        reply.contexts.clear();
                    else if (!prompt_fits(reply.contexts)) {
                        auto effect = out.receipt ? out.receipt->effect : ir::Effect::unknown;
                        auto rejected = make_error_result(
                            {original.call_id, original.tool_name}, "prompt_context_limit",
                            "No prompt was injected. Attached instructions exceed the " +
                                std::to_string(prompt_context_bytes) +
                                " byte limit. Request a shorter version or read the material in sections.",
                            "do_not_retry", "native.execution", effect);
                        return abort_unpublished(
                            {FaultKind::schema, Extent::uncertain, "prompt context exceeds budget"},
                            transfer::move(rejected));
                    }
                }
                out.result.value.content.assign(std::exchange(reply.content, {}));
                out.result.value.ok = reply.ok;
                out.result.value.status.assign(reply.status.empty()
                                                   ? (reply.ok ? "ok" : "error")
                                                   : std::exchange(reply.status, {}));
                if (!reply.structured_json.empty())
                    out.result.structured_json.emplace(std::exchange(reply.structured_json, {}));
                out.provider_id.assign(reply.provider_id.empty()
                                           ? "python.tool_facet"
                                           : std::exchange(reply.provider_id, {}));
                out.stop_after_batch = reply.stop_after_batch;
                out.finalization_required = reply.finalization_required;
                if (reply.stagnation_structured_json)
                    out.stagnation_structured_json.emplace(
                        std::exchange(*reply.stagnation_structured_json, {}));
                if (reply.stagnation_text)
                    out.stagnation_text.emplace(std::exchange(*reply.stagnation_text, {}));
                if (reply.ok && reply.offer_success_hints) {
                    if (self->success_hint)
                        out.success_hint.emplace(std::exchange(*self->success_hint, {}));
                    else if (reply.success_hint)
                        out.success_hint.emplace(std::exchange(*reply.success_hint, {}));
                }
                out.echo_tag.assign(std::exchange(self->echo_tag, {}));
                out.echo_alias.assign(std::exchange(self->input.request.alias, {}));
                lease::access::make_rw(out.contexts).assign(std::exchange(reply.contexts, {}));
                out.meta.assign(std::exchange(reply.meta, {}));
                budget_receipt(&out, max_chars, snap_root, self->context_purpose);
                if (reply.delivery_token && !reply.delivery_token->empty()) {
                    auto custody =
                        self->admission.delivery(std::exchange(*reply.delivery_token, {}),
                                                 std::exchange(out.commit_delivery, {}),
                                                 std::exchange(out.abort_delivery, {}));
                    if (custody.state->asynchronous_delivery()) {
                        lease::access::make_rw(custody.slot->submit)
                            .assign([loop = handle->loop](DeliveryPin pin,
                                                          ToolFacetDeliveryAction action,
                                                          DeliveryDone done) {
                                DeliveryJob::submit(loop, transfer::move(pin), action,
                                                    transfer::move(done));
                            });
                        lease::access::make_rw(out.physical_delivery)
                            .assign([custody](ToolFacetDeliveryAction action, DeliveryDone done) {
                                custody.slot->submit(custody, action, transfer::move(done));
                            });
                    } else {
                        lease::access::make_rw(out.commit_delivery).assign([custody]() noexcept {
                            return DeliveryPin(custody).settle(ToolFacetDeliveryAction::commit);
                        });
                        lease::access::make_rw(out.abort_delivery).assign([custody]() noexcept {
                            return DeliveryPin(custody).settle(ToolFacetDeliveryAction::abort);
                        });
                        lease::access::make_rw(out.acknowledge).assign([custody]() noexcept {
                            return DeliveryPin(custody).settle(
                                ToolFacetDeliveryAction::acknowledge);
                        });
                    }
                }
                if (!reply.refresh_provider.empty()) {
                    auto complete = ff_static::bind_once(
                        [cb = transfer::move(cb)](auto result_slot, auto metadata,
                                                  ToolPluginReceipt publication) {
                            auto out = transfer::move(result_slot);

                            if (!publication.ok) {
                                out.result.value.ok = false;
                                out.result.value.status.assign("error");
                                out.result.value.content +=
                                    "\nTool catalogue refresh failed. " + publication.diagnostic;
                                out.result.structured_json.emplace(ir::Json{
                                    {"error",
                                     {{"code", "projection_failed"},
                                      {"retry", "reconcile_first"}}}}.dump());
                                out.receipt.emplace(InvocationReceipt{
                                    InvocationKind::failed,
                                    out.result.value.effect.value_or(ir::Effect::unknown),
                                    execution::Retry::reconcile_first});
                                out.success_hint.reset();
                                metadata.assign(ir::Json{{"code", "projection_failed"}}.dump());
                            }
                            append_model_metadata(&out, metadata);
                            cb(transfer::move(out));
                        },
                        transfer::move(out), std::exchange(reply.model_metadata_json, {}));
                    if (!self->management || !reply.receipt || reply.delivery_token) {
                        ToolPluginReceipt refused{};
                        refused.diagnostic.assign("refresh requires a managed provider receipt");
                        return complete(transfer::move(refused));
                    }
                    return (*self->management)
                        ->refresh(std::exchange(reply.refresh_provider, {}), generation,
                                  transfer::move(complete));
                }
                append_model_metadata(&out, reply.model_metadata_json);
                cb(transfer::move(out));
            }) != 0)
            return Enqueue::full;

        // End the input writer before reporting submission. The callback has
        // a distinct mailbox and can arrive even while run() is on the stack.
        auto* pending = job.release();
        auto state = pending->admission.state;
        flux_foundry::task_wrapper_sbo work{ff_static::bind_once(
            [state, signal = pending->signal](auto input) noexcept {
                {
                    auto writer = transfer::move(input);
                    writer->run(state, signal);
                }
                signal->submitted();
            },
            lease::access::make_rw<lease::access::shared>(pending->input))};
        if (!state->submit(transfer::move(work))) {
            uv_close(interop::uv_handle(&pending->async), FacetWorkJob::retire);
            return Enqueue::full;
        }
        return Enqueue::queued;
    }

    template <class Work, class Result>
    Enqueue submit_lane(Work, std::function<void(Result)>) const noexcept;
    struct NativeOutput {
        std::string outer, root;
        std::size_t limit{};
        std::string alias{};
        ToolCallOutcome deliver(ToolCallOutcome result) {
            if (auto* ok = std::get_if<ToolCallResult>(&result)) {
                ok->result.value.name.assign(std::exchange(outer, {}));
                ok->echo_alias.assign(std::exchange(alias, {}));
                if (!ok->result.value.ok && !ok->receipt) {
                    ok->receipt.emplace(InvocationReceipt{InvocationKind::failed,
                                                          ir::Effect::unknown,
                                                          execution::Retry::reconcile_first});
                    ok->result.value.effect.emplace(ir::Effect::unknown);
                }
                budget_receipt(ok, limit, root, ContentPurpose::tool_output);
                append_model_metadata(ok, {});
            }
            return result;
        }
    };
    struct NativeDelivery {
        NativeToolWork work;
        NativeOutput output;
        ToolCallOutcome apply() {
            return output.deliver(work());
        }
    };
    Enqueue invoke_native(NativeOperation const* operation, ToolCallRequest req, std::string outer,
                          NativeToolDone finish) {
        NativeOutput output{transfer::move(outer), snapshot_root_, max_inline_chars_};
        if (output.outer != req.tool_name)
            output.alias.assign(req.tool_name);
        if (auto* start = std::get_if<NativeToolStart>(operation)) {
            return defer(ff_static::bind_once(
                [begin = *start](auto request, auto output, auto finish) {
                    begin(transfer::move(request),
                          ff_static::bind_once(
                              [](NativeOutput render, NativeToolDone complete,
                                 ToolCallOutcome result) {
                                  complete(render.deliver(transfer::move(result)));
                              },
                              transfer::move(output), std::exchange(finish, {})));
                },
                transfer::move(req), transfer::move(output), transfer::move(finish)));
        }
        if (auto* prepare = std::get_if<NativeToolPreparation>(operation)) {
            bool detached = parallel_.contains(req.tool_name);
            auto work = (*prepare)(transfer::move(req));
            if (!work)
                return schedule_deferred(transfer::move(finish),
                                         Fault{FaultKind::unavailable, Extent::not_applied,
                                               "native work preparation failed"});
            if (detached) {
                struct Detached {
                    uv_work_t task{};
                    NativeDelivery delivery;
                    NativeToolDone done;
                    FacetAccess owner;
                    std::optional<ToolCallOutcome> result;
                    Detached(NativeDelivery work, NativeToolDone complete, FacetAccess state)
                        : delivery(transfer::move(work)), done(transfer::move(complete)),
                          owner(transfer::move(state)) {
                        uv_req_set_data(interop::uv_request(&task), this);
                    }
                };
                auto state = facet_owner_->access;
                auto job = storage::try_owner<Detached>(
                    NativeDelivery{transfer::move(work), transfer::move(output)},
                    transfer::move(finish), state);
                if (!job)
                    return Enqueue::full;
                if (!state->acquire())
                    return Enqueue::closed;
                if (uv_queue_work(
                        loop_, &job->task,
                        [](uv_work_t* t) {
                            auto* j = static_cast<Detached*>(t->data);
                            j->result.emplace(j->delivery.apply());
                        },
                        [](uv_work_t* t, int rc) {
                            std::unique_ptr<Detached> j(static_cast<Detached*>(t->data));
                            if (j->owner->alive()) {
                                if (rc || !j->result)
                                    j->done(Fault{FaultKind::unavailable, Extent::uncertain,
                                                  "detached work failed"});
                                else
                                    j->done(std::exchange(j->result, std::nullopt).value());
                            }
                            j->owner->complete();
                        })) {
                    job.reset();
                    state->complete();
                    return Enqueue::full;
                }
                (void)job.release();
                return Enqueue::queued;
            }
            return submit_lane<NativeDelivery, ToolCallOutcome>(
                {transfer::move(work), transfer::move(output)}, transfer::move(finish));
        }
        auto result = std::get<NativeToolHandler>(*operation)(transfer::move(req));
        return defer(ff_static::bind_once(
            [finish = transfer::move(finish)](auto output, auto result) {
                finish(output.deliver(transfer::move(result)));
            },
            transfer::move(output), transfer::move(result)));
    }

    Enqueue
    submit(ToolCallRequest req, std::function<void(ToolCallOutcome)> finish,
           std::optional<lease::access::shared_access<Management const>> management) noexcept {
        if (!loop_ || facet_owner_->calls.closing())
            return Enqueue::closed;
        if (!req.allow_tools)
            return schedule_deferred(transfer::move(finish),
                                     Fault{FaultKind::revoked, Extent::not_applied,
                                           "tool invocation disabled for this round"});
        if (!ir::valid_utf8(req.tool_name) || !ir::valid_utf8(req.call_id) ||
            !ir::valid_utf8(req.turn_id))
            return schedule_deferred(transfer::move(finish),
                                     Fault{FaultKind::schema, Extent::not_applied,
                                           "invalid tool invocation identity encoding"});
        if (!req.arguments.is_object() || ir::validate_wire_json(&req.arguments))
            return schedule_deferred(
                transfer::move(finish),
                make_error_result({req.call_id, req.tool_name}, "invalid_arguments",
                                  "expected a JSON object with valid wire values"));
        // Only resident discovery, snapshot reads and the canonical file read are
        // audited here. In particular call_tool cannot tunnel a mutation.
        if (req.read_only) {
            const bool discovery = discovery_builtins_ &&
                                   (req.tool_name == "search_tools" || req.tool_name == "man_tool");
            const bool snapshot =
                snapshot_reader_builtin_ && req.tool_name == "read_result_snapshot";
            if (req.transform || (!discovery && !snapshot && req.tool_name != "read_file"))
                return schedule_deferred(
                    transfer::move(finish),
                    make_error_result(
                        {req.call_id, req.tool_name}, "invalid_route",
                        "This read-only side question only permits search_tools, man_tool, read_file and read_result_snapshot when available. Leave other calls to the main conversation."));
        }
        if (req.transform && (!discovery_builtins_ || req.tool_name != "call_tool"))
            return schedule_deferred(
                transfer::move(finish),
                Fault{FaultKind::stale, Extent::not_applied, "invalid transform route"});
        if (snapshot_reader_builtin_ && req.tool_name == "read_result_snapshot") {
            return schedule_deferred(transfer::move(finish),
                                     handle_read_snapshot(transfer::move(req)));
        }
        if (discovery_builtins_) {
            if (req.tool_name == "search_tools")
                return schedule_deferred(transfer::move(finish),
                                         handle_search_tools(transfer::move(req)));
            if (req.tool_name == "man_tool")
                return schedule_deferred(transfer::move(finish),
                                         handle_man_tool(transfer::move(req)));
            if (req.tool_name == "call_tool") {
                const bool named = req.arguments.contains("name");
                const auto key = named ? "name" : "alias";
                const auto args = named ? "args" : "arguments";
                const bool supplied = req.arguments.contains(args);
                auto invalid = [this, request = &req, complete = &finish](std::string message) {
                    return schedule_deferred(
                        std::exchange(*complete, {}),
                        make_error_result({request->call_id, request->tool_name},
                                          "invalid_arguments",
                                          "call_tool: " + transfer::move(message)));
                };
                if (!req.arguments.contains(key))
                    return invalid("name is required");
                if (req.arguments.contains("name") && req.arguments.contains("alias"))
                    return invalid("specify only one of name and alias");
                if (!req.arguments[key].is_string())
                    return invalid(std::string(key) + " must be a string");
                if (req.arguments.contains(named ? "arguments" : "args"))
                    return invalid(named ? "use args with name, not arguments"
                                         : "use arguments with alias, not args");
                if (supplied && !req.arguments[args].is_object())
                    return invalid(std::string(args) + " must be a JSON object");
                if (req.arguments.size() != (supplied ? 2u : 1u))
                    return invalid(
                        "unexpected argument; accepted fields: name, args (or alias, arguments)");
                auto alias = trim_whitespace(req.arguments[key].get<std::string>());
                if (alias.empty())
                    return invalid(std::string(key) + " must not be blank");
                ir::Json inner_args =
                    supplied ? std::exchange(req.arguments[args], {}) : ir::Json::object();
                if (req.transform) {
                    auto state = facet_owner_->access;
                    auto found = facet_owner_->suspended.find({req.turn_id, req.call_id});
                    if (found == facet_owner_->suspended.end() || found->second.alias != alias ||
                        found->second.arguments_json != inner_args.dump() ||
                        found->second.round_index != req.round_index ||
                        found->second.call_index != req.position.index ||
                        found->second.batch_size != req.position.count)
                        return schedule_deferred(transfer::move(finish),
                                                 Fault{FaultKind::stale, Extent::not_applied,
                                                       "invalid transform continuation"});
                    auto prior = std::exchange(found->second, {});
                    facet_owner_->suspended.erase(found);
                    auto queued = dispatch_facet_call(transfer::move(req), transfer::move(alias),
                                                      std::exchange(prior.canonical, {}),
                                                      std::exchange(prior.arguments_json, {}),
                                                      "indirect", transfer::move(finish),
                                                      transfer::move(management), prior.generation);
                    state->release_generation(prior.generation);
                    return queued;
                }
                if (!dispatch_)
                    return schedule_deferred(transfer::move(finish),
                                             make_error_result({req.call_id, req.tool_name},
                                                               "unavailable",
                                                               "dispatch index unavailable"));
                if (management && (*management)->fenced(alias))
                    return schedule_deferred(
                        transfer::move(finish),
                        make_error_result(
                            {req.call_id, req.tool_name}, "provider_switching",
                            "Plugin retirement in progress. Wait for the published routes before retrying.",
                            "safe", "native.execution", ir::Effect::not_started));
                if (management && (*management)->unavailable(alias))
                    return schedule_deferred(
                        transfer::move(finish),
                        make_error_result(
                            {req.call_id, req.tool_name}, "manager_unavailable",
                            "The Manager exited. No call was submitted. Check plugin status and wait for attachment recovery before retrying.",
                            "reconcile_first", "native.execution", ir::Effect::not_started));
                auto route = dispatch_->resolve(alias, execution::Mode::indirect);
                if (!route.outcome) {
                    return schedule_deferred(
                        transfer::move(finish),
                        make_error_result({req.call_id, req.tool_name}, "invalid_route",
                                          std::string(route.outcome.diagnostic) + ": " + alias));
                }
                auto canonical = dispatch_->canonical(alias);
                if (!canonical.outcome) {
                    return schedule_deferred(transfer::move(finish),
                                             make_error_result({req.call_id, req.tool_name},
                                                               "unknown_alias",
                                                               "unknown indirect alias: " + alias));
                }
                if (resident_management_ && alias == "manage_plugin") {
                    // Resident advances only after this receipt. No read_file prefetch crosses
                    // call_tool, and the next invocation resolves against the published routes.
                    if (!management || canonical.canonical != "op_plugin_mgmt_manage" ||
                        !req.position.valid())
                        return schedule_deferred(
                            transfer::move(finish),
                            make_error_result(
                                {req.call_id, req.tool_name}, "invalid_route",
                                "Plugin management requires a valid resident invocation."));
                    auto invalid = [this, request = &req, complete = &finish](std::string detail) {
                        return schedule_deferred(
                            std::exchange(*complete, {}),
                            make_error_result({request->call_id, request->tool_name},
                                              "invalid_arguments",
                                              "manage_plugin: " + transfer::move(detail)));
                    };
                    if (!inner_args.contains("name"))
                        return invalid("name is required");
                    if (!inner_args["name"].is_string() ||
                        trim_whitespace(inner_args["name"].get_ref<std::string const&>()).empty())
                        return invalid("name must be a nonblank string");
                    if (!inner_args.contains("operation"))
                        return invalid("operation is required");
                    if (!inner_args["operation"].is_string())
                        return invalid("operation must be a string");
                    if (inner_args.size() != 2)
                        return invalid("unexpected argument; accepted fields: name, operation");
                    auto name = inner_args["name"].get<std::string>();
                    auto op = inner_args["operation"].get<std::string>();
                    ToolPluginAction action;
                    if (op == "attach")
                        action = ToolPluginAction::attach;
                    else if (op == "detach")
                        action = ToolPluginAction::detach;
                    else if (op == "enable")
                        action = ToolPluginAction::enable;
                    else if (op == "disable")
                        action = ToolPluginAction::disable;
                    else if (op == "reload")
                        action = ToolPluginAction::reload;
                    else
                        return invalid(
                            "operation must be attach, detach, enable, disable or reload");
                    if (!(*management)->manages(name))
                        return schedule_deferred(
                            transfer::move(finish),
                            make_error_result(
                                {req.call_id, req.tool_name}, "invalid_route",
                                "No independently manageable tool plugin with this name."));
                    return defer([port = transfer::move(management).value(),
                                  req = transfer::move(req), finish = transfer::move(finish),
                                  name = transfer::move(name), op = transfer::move(op), action,
                                  limit = max_inline_chars_, root = snapshot_root_]() {
                        auto code = port->begin(
                            name, action,
                            [name, op, req, finish, limit, root](ToolPluginReceipt receipt) {
                                ir::Json result = {
                                    {"plugin_id", name},
                                    {"operation", op},
                                    {"status", receipt.ok ? "ok" : "error"},
                                    {"attached", receipt.attached},
                                    {"enabled", receipt.enabled},
                                    {"preference_unknown", receipt.preference_unknown},
                                    {"logical_unload_committed", receipt.logical_unload_committed},
                                    {"generation", receipt.generation}};
                                auto out = receipt.ok
                                               ? make_ok_result({req.call_id, req.tool_name},
                                                                result, "builtin:plugins")
                                               : make_error_result(
                                                     {req.call_id, req.tool_name},
                                                     "plugin_management_failed", receipt.diagnostic,
                                                     "reconcile_first", "builtin:plugins");
                                out.echo_alias.assign("manage_plugin");
                                if (receipt.reconciliation_only)
                                    wire_json::put(&result, "reconciliation_only", true);
                                if (!receipt.ok) {
                                    out.receipt->retry.emplace(execution::Retry::reconcile_first);
                                    wire_json::put(&result, "reason", receipt.diagnostic);
                                    out.result.structured_json.emplace(result.dump());
                                    out.result.value.content.assign(*out.result.structured_json);
                                }
                                if (receipt.changed) {
                                    out.receipt->effect = ir::Effect::applied;
                                    out.result.value.effect.emplace(out.receipt->effect);
                                } else if (receipt.preference_unknown &&
                                           !receipt.reconciliation_only) {
                                    out.receipt->effect = ir::Effect::unknown;
                                    out.result.value.effect.emplace(out.receipt->effect);
                                }
                                budget_receipt(&out, limit, root, ContentPurpose::tool_output);
                                if (!receipt.ok) {
                                    out.failure_advice.emplace(ToolCallResult::FailureAdvice{
                                        "plugin_management_failed",
                                        receipt.logical_unload_committed
                                            ? "Logical unload already committed. Check the saved enablement and current attachment before any further change. Do not repeat the unload."
                                        : receipt.preference_unknown
                                            ? "Verify saved enablement and current attachment before retrying. The saved preference is unconfirmed."
                                            : "Check the reported attachment and enablement, then resolve the reported blocker before retrying."});
                                    append_model_metadata(&out, {});
                                }
                                finish(transfer::move(out));
                            });
                        if (code == Enqueue::full)
                            finish(make_error_result({req.call_id, req.tool_name}, "unavailable",
                                                     "Plugin management is busy.", "safe"));
                        else if (code != Enqueue::queued)
                            finish(make_error_result(
                                {req.call_id, req.tool_name}, "unavailable",
                                "Plugin management did not accept the operation."));
                    });
                }
                if (auto found = native_handlers_.find(alias); found != native_handlers_.end()) {
                    auto outer = std::exchange(req.tool_name, {});
                    req.tool_name.assign(transfer::move(alias));
                    wire_json::replace(&req.arguments, transfer::move(inner_args));
                    return invoke_native(&found->second, transfer::move(req), transfer::move(outer),
                                         transfer::move(finish));
                }
                return dispatch_facet_call(transfer::move(req), transfer::move(alias),
                                           transfer::move(canonical).canonical, inner_args.dump(),
                                           "indirect", transfer::move(finish),
                                           transfer::move(management), 0);
            }
        }

        // Direct tool call path: validate through DispatchIndex first!
        auto normalized = trim_whitespace(req.tool_name);
        if (!dispatch_)
            return schedule_deferred(transfer::move(finish),
                                     make_error_result({req.call_id, req.tool_name}, "unavailable",
                                                       "no dispatch index configured"));
        if (management && (*management)->fenced(normalized))
            return schedule_deferred(
                transfer::move(finish),
                make_error_result(
                    {req.call_id, req.tool_name}, "provider_switching",
                    "Plugin retirement in progress. Wait for the published routes before retrying.",
                    "safe", "native.execution", ir::Effect::not_started));
        if (management && (*management)->lost_override(normalized))
            return schedule_deferred(
                transfer::move(finish),
                make_error_result(
                    {req.call_id, req.tool_name}, "provider_unavailable",
                    "The replacement failed after retirement. Inspect plugin status and explicitly reattach the enhanced provider or detach it to select the basic one.",
                    "reconcile_first", "native.execution", ir::Effect::not_started));
        if (management && (*management)->unavailable(normalized))
            return schedule_deferred(
                transfer::move(finish),
                make_error_result(
                    {req.call_id, req.tool_name}, "manager_unavailable",
                    "The Manager exited. No call was submitted. Check plugin status and wait for attachment recovery before retrying.",
                    "reconcile_first", "native.execution", ir::Effect::not_started));
        auto selected = dispatch_->select_model(req.tool_name, normalized);
        if (!selected.route.outcome) {
            return schedule_deferred(
                transfer::move(finish),
                make_error_result({req.call_id, req.tool_name}, "unknown_tool",
                                  std::string(selected.route.outcome.diagnostic) + ": " +
                                      req.tool_name));
        }
        auto canonical = dispatch_->canonical(normalized);
        if (!canonical.outcome) {
            return schedule_deferred(transfer::move(finish),
                                     make_error_result({req.call_id, req.tool_name}, "unknown_tool",
                                                       "unknown tool alias: " + req.tool_name));
        }
        if (req.read_only &&
            (canonical.canonical != "op_file_read" || native_handlers_.contains(normalized)))
            return schedule_deferred(transfer::move(finish),
                                     make_error_result({req.call_id, req.tool_name},
                                                       "invalid_route",
                                                       "Unaudited side-question tool binding."));
        if (auto found = native_handlers_.find(normalized); found != native_handlers_.end()) {
            auto outer = req.tool_name;
            return invoke_native(&found->second, transfer::move(req), transfer::move(outer),
                                 transfer::move(finish));
        }
        auto arguments = req.arguments.dump();
        return dispatch_facet_call(transfer::move(req), transfer::move(normalized),
                                   transfer::move(canonical).canonical, transfer::move(arguments),
                                   "direct", transfer::move(finish), transfer::move(management), 0);
    }
};

NativeToolExecutionHost::NativeToolExecutionHost(std::unique_ptr<Impl> impl) noexcept
    : impl_(transfer::move(impl)) {}

std::optional<std::vector<std::string>>
NativeToolExecutionHost::Management::manager_routes(std::string id) const {
    if (auto owner = state->probes.find(id); owner != state->probes.end())
        return owner->second;
    return state->host->catalog_routes(transfer::move(id));
}
std::optional<std::vector<std::string>>
NativeToolExecutionHost::catalog_routes(std::string id) const {
    if (!impl_->catalog_)
        return {};
    execution::CatalogQuery query{};
    query.module.assign(transfer::move(id));
    auto selection = impl_->catalog_->select(transfer::move(query));
    if (selection.code == execution::CatalogCode::ok)
        return transfer::move(selection).selected;
    std::fputs("Manager route quarantine failed\n", stderr);
    return {};
}
void NativeToolExecutionHost::Management::after_deadline_write() const noexcept {
    state->host->notify_deadline_write();
}
void NativeToolExecutionHost::notify_deadline_write() const noexcept {
    if (impl_->service_deadline_ && deadline_changed_)
        deadline_changed_(true);
}
bool NativeToolExecutionHost::reserve_continuation() noexcept {
    return impl_->facet_owner_->calls.try_acquire();
}
void NativeToolExecutionHost::release_continuation() noexcept {
    auto guard = impl_->facet_owner_->access;
    guard->complete();
}
void NativeToolExecutionHost::settle_channel_change(PluginChangeDone done,
                                                    ToolPluginReceipt receipt) noexcept {
    auto guard = impl_->facet_owner_->access;
    done(transfer::move(receipt));
    guard->complete();
}

void NativeToolExecutionHost::quiesce(std::function<void()> joined) noexcept {
    auto guard = impl_->facet_owner_->access;
    if (management_ && management_->state->clock) {
        if (guard->acquire())
            lease::access::make_rw(management_->state->clock->closed).assign([guard] {
                guard->complete();
            });
        management_->state->clock.reset();
    }
    guard->close(transfer::move(joined));
}

NativeToolExecutionHost::~NativeToolExecutionHost() {
    if (management_)
        management_->state->clock.reset();
    if (!impl_ || !impl_->facet_owner_)
        return;
    auto owner = std::exchange(impl_->facet_owner_, {});
    owner->retired.notify();
    (void)owner->calls.request_close();
    if (!owner->drained()) {
        // The last pin consumes this obligation in notify_drained().
        auto* pending = owner.release();
        pending->drain.reset(pending);
    }
}

NativeToolExecutionHost::CreateResult
NativeToolExecutionHost::create(uv_loop_s* loop, NativeToolHostOptions options) noexcept {
    if (!loop)
        return ToolHostError{ToolHostCode::invalid_manifest, "null libuv loop"};
    auto publisher = std::exchange(options.publish_controls, {});
    auto resolver = std::exchange(options.resolve_action, {});
    auto captures = std::exchange(options.control_captures, {});
    auto text = std::exchange(options.control_text, {});
    auto reviews = std::exchange(options.control_reviews, {});
    auto allowed = std::exchange(options.installed_tool_plugins, {});
    auto community_versions = std::exchange(options.community_versions, {});
    auto task_events = std::exchange(options.task_events, {});
    auto channels = std::exchange(options.channel_plugins, {});
    auto description = options.describe();
    if (std::holds_alternative<std::string>(description))
        return ToolHostError{ToolHostCode::facet_error,
                             std::get<std::string>(transfer::move(description))};
    auto merged = std::get<ToolFacetManifest>(transfer::move(description));
    auto facet = std::exchange(options.facet, {});
    for (auto id = merged.manageable.cbegin(); id != merged.manageable.cend(); ++id)
        if (std::ranges::find(allowed, *id) == allowed.end())
            return ToolHostError{ToolHostCode::invalid_manifest,
                                 "unbound plugin management target"};
    auto unavailable = std::exchange(merged.unavailable_on_start, {});
    auto disabled = std::exchange(options.disabled_tool_plugins, {});
    auto defaults = std::exchange(options.default_disabled_tool_plugins, {});
    auto dependencies = std::exchange(options.tool_dependencies, {});
    auto database = std::exchange(options.preference_database, {});
    std::unordered_map<std::string, std::string> reserved;
    for (auto slot : transfer::Drain{std::exchange(merged.dormant, {})}) {
        if ((disabled.empty() && unavailable.empty()) ||
            !reserved.emplace(slot.tool.name, std::exchange(slot.canonical, {})).second)
            return ToolHostError{ToolHostCode::invalid_manifest,
                                 "invalid disabled provider declarations"};
        merged.provider_tools.push_back(transfer::move(slot).tool);
    }
    auto controls = std::exchange(merged.controls, {});
    if (!controls.empty() && (!publisher || !resolver || merged.manageable.empty()))
        return ToolHostError{ToolHostCode::invalid_manifest, "unbound human control owner"};
    auto granted = std::exchange(options.execution_extensions, {});
    auto offer = std::exchange(merged.extension, {});
    if (offer && (std::ranges::find(granted, offer->id) == granted.end() ||
                  std::ranges::find(allowed, offer->id) == allowed.end()))
        return ToolHostError{ToolHostCode::invalid_manifest, "ungranted execution extension"};
    auto probes = std::exchange(merged.idle_probes, {});
    auto managers = std::exchange(merged.manager_pids, {});
    auto assembled = Impl::assemble(transfer::move(merged), transfer::move(options), false);
    if (std::holds_alternative<ToolHostError>(assembled))
        return std::get<ToolHostError>(transfer::move(assembled));
    auto impl = std::get<std::unique_ptr<Impl>>(transfer::move(assembled));
    impl->loop_ = loop;
    auto definitions = ir::tool_definitions(&impl->frozen_tools_);
    for (auto tool = definitions.begin(); tool != definitions.end(); ++tool)
        impl->frozen_bindings_.emplace(
            tool->name,
            impl->dispatch_ ? impl->dispatch_->canonical(tool->name).canonical : std::string{});
    for (auto item = reserved.begin(); item != reserved.end(); ++item) {
        auto found = impl->frozen_bindings_.find(item->first);
        if (found == impl->frozen_bindings_.end() || !found->second.empty())
            return ToolHostError{ToolHostCode::invalid_manifest, "disabled route conflict"};
        found->second.assign(std::exchange(item->second, {}));
    }
    auto owner = storage::try_owner<FacetState>(transfer::move(facet));
    if (!owner || (owner->facet && !owner->worker))
        return ToolHostError{ToolHostCode::facet_error, "tool service allocation failed"};
    if (owner->worker) {
        if (auto code = owner->worker->error(); code)
            return ToolHostError{ToolHostCode::facet_error,
                                 std::string("tool FF worker initialization failed: ") +
                                     uv_strerror(code)};
    }
    lease::access::make_rw(impl->facet_owner_).assign(transfer::move(owner));
    auto host = storage::try_owner<NativeToolExecutionHost>(transfer::move(impl));
    if (!host)
        return ToolHostError{ToolHostCode::invalid_manifest, "allocation failed"};
    if (!host->impl_->manageable_.empty() || host->impl_->resident_management_) {
        auto installed = host->impl_->manageable_;
        if (!host->impl_->facet_owner_->facet)
            return ToolHostError{ToolHostCode::invalid_manifest, "missing plugin facet"};
        for (auto item = channels.providers.cbegin(); item != channels.providers.cend(); ++item)
            if (item->second.version.empty() || !channels.change || item->first.empty() ||
                std::ranges::find(installed, item->first) != installed.end())
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "ambiguous channel management target"};
        auto endpoints = Management::Ports{transfer::move(task_events), transfer::move(channels),
                                           transfer::move(publisher),   transfer::move(resolver),
                                           transfer::move(captures),    transfer::move(text),
                                           transfer::move(reviews)};
        auto management = storage::try_owner<Management>(
            lease::access::make_rw(*host), host->generation(), transfer::move(endpoints));
        if (!management || !management->state)
            return ToolHostError{ToolHostCode::invalid_manifest,
                                 "plugin management allocation failed"};
        lease::access::make_rw(host->management_).assign(transfer::move(management));
        host->management_->state->database.assign(transfer::move(database));
        for (auto id : transfer::Drain{transfer::move(installed)}) {
            bool active = std::ranges::find(disabled, id) == disabled.end();
            bool default_enabled = std::ranges::find(defaults, id) == defaults.end();
            auto required = std::exchange(dependencies[id], {});
            auto mounted = active && std::ranges::find(unavailable, id) == unavailable.end();
            Management::Registration registration{
                mounted, active, {}, default_enabled, transfer::move(required)};
            if (auto observer = community_versions.find(id); observer != community_versions.end()) {
                registration.source = pm::Source::third_party;
                registration.community_version.assign(observer->second);
            }
            if (id.empty() ||
                id.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != id.npos ||
                !host->management_->state->entries
                     .try_emplace(transfer::move(id), transfer::move(registration))
                     .second)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "invalid installed tool plugin"};
        }
        if (!host->management_->configure_dependencies())
            return ToolHostError{ToolHostCode::invalid_manifest,
                                 "invalid installed tool dependency graph"};
        auto* registry = &*host->management_->state;
        if (offer) {
            auto active = registry->entries.find(offer->id);
            if (active == registry->entries.end() ||
                active->second.attached != probes.contains(offer->id) ||
                !registry->extension.initialize(transfer::move(offer).value(), host->generation(),
                                                active->second.attached))
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "execution extension admission refused"};
        }
        lease::access::make_rw(registry->probes).assign(transfer::move(probes));
        lease::access::make_rw(registry->managers).assign(transfer::move(managers));
        if (!registry->managers.empty() && !host->management_->supervise(loop))
            return ToolHostError{ToolHostCode::invalid_manifest, "manager watch unavailable"};
        for (auto group : transfer::Drain{transfer::move(controls)}) {
            auto id = group.owner;
            auto found = registry->entries.find(id);
            if (found == registry->entries.end() || !found->second.attached ||
                group.binding_generation != host->generation() || registry->controls.contains(id))
                return ToolHostError{ToolHostCode::invalid_manifest, "invalid human control owner"};
            auto review_slot = host->management_->review_slot(group.owner, group.actions);
            auto published = registry->ports.publish_controls(transfer::move(group), {});
            if (published.code != execution::GateCode::ok)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "plugin command registration refused"};
            registry->controls.emplace(
                id, Management::State::Grant{published.mount, host->generation(), review_slot});
        }
        auto const* providers = &registry->ports.channels.providers;
        for (auto item = providers->cbegin(); item != providers->cend(); ++item)
            registry->entries.try_emplace(
                item->first, Management::Registration{item->second.enabled,
                                                      item->second.enabled,
                                                      {},
                                                      item->second.default_enabled,
                                                      {},
                                                      {},
                                                      item->second.version,
                                                      1,
                                                      item->second.origin == ChannelOrigin::builtin
                                                          ? pm::Source::first_party
                                                          : pm::Source::third_party});
    }
    return host;
}

Enqueue
NativeToolExecutionHost::manage_plugin(std::string id, ToolPluginAction action,
                                       std::function<void(ToolPluginReceipt)> finish) noexcept {
    if (!management_ || !impl_->owner_.here())
        return Enqueue::invalid;
    if (impl_->facet_owner_->calls.closing())
        return Enqueue::closed;
    return management_->begin(transfer::move(id), action, transfer::move(finish));
}

std::variant<std::unique_ptr<NativeToolExecutionHost::Impl>, ToolHostError>
NativeToolExecutionHost::Impl::assemble(ToolFacetManifest merged, NativeToolHostOptions options,
                                        bool replacing) {
    auto impl = storage::try_owner<Impl>();
    if (!impl)
        return ToolHostError{ToolHostCode::invalid_manifest, "allocation failed"};
    if (!merged.generation || merged.dispatch.generation != merged.generation ||
        merged.catalog.generation != merged.generation ||
        (merged.search_rank && merged.search_rank->generation != merged.generation))
        return ToolHostError{ToolHostCode::invalid_manifest, "inconsistent tool facet generation"};
    impl->generation_ = merged.generation;
    impl->max_inline_chars_ = options.max_inline_chars;
    impl->snapshot_root_.assign(std::exchange(options.snapshot_root, {}));
    impl->resident_management_ = merged.resident_management;
    impl->service_deadline_ = merged.service_deadline;
    lease::access::make_rw(impl->parallel_).assign(std::exchange(merged.parallel, {}));
    lease::access::make_rw(impl->guidance_.guides).assign(std::exchange(merged.guides, {}));
    lease::access::make_rw(impl->deadline_writes_)
        .assign(std::exchange(merged.deadline_writes, {}));
    lease::access::make_rw(impl->manageable_).assign(std::exchange(merged.manageable, {}));
    lease::access::make_rw(impl->echo_tags_).assign(std::exchange(merged.echo_tags, {}));
    lease::access::make_rw(impl->context_purposes_)
        .assign(std::exchange(merged.context_purposes, {}));
    for (auto route = merged.transform_routes.begin(); route != merged.transform_routes.end();
         ++route) {
        if (!read_range::any(merged.dispatch.aliases.cbegin(), merged.dispatch.aliases.cend(),
                             [route](auto const* entry) {
                                 return entry->alias == route->alias &&
                                        entry->canonical == route->canonical &&
                                        entry->mode == execution::Mode::indirect &&
                                        !entry->provider_visible;
                             }) ||
            !route->policy.valid() ||
            !impl->transform_routes_
                 .emplace(
                     std::exchange(route->alias, {}),
                     Impl::TransformBinding{std::exchange(route->canonical, {}), route->policy})
                 .second)
            return ToolHostError{ToolHostCode::facet_error, "invalid isolated transform binding"};
    }
    if (!replacing && merged.resident_recall) {
        if (!options.bind_recall || !options.bind_recall().operation)
            return ToolHostError{ToolHostCode::facet_error,
                                 "resident memory recall binding unavailable"};
        lease::access::make_rw(impl->bind_recall_).assign(std::exchange(options.bind_recall, {}));
    }
    if (!replacing && !merged.resident_mutations.empty()) {
        if (!merged.resident_recall || !options.bind_mutation || !options.bind_mutation().operation)
            return ToolHostError{ToolHostCode::facet_error,
                                 "resident memory mutation binding unavailable"};
        lease::access::make_rw(impl->mutation_aliases_)
            .assign(std::exchange(merged.resident_mutations, {}));
        lease::access::make_rw(impl->bind_mutation_)
            .assign(std::exchange(options.bind_mutation, {}));
    }
    if (merged.search_rank) {
        // With rank facts on the wire they are the only search authority: every
        // facet tool needs a record and every record a facet tool.
        for (auto entry = merged.dispatch.aliases.cbegin(); entry != merged.dispatch.aliases.cend();
             ++entry) {
            bool ranked = false;
            for (auto record = merged.search_rank->records.cbegin();
                 record != merged.search_rank->records.cend(); ++record)
                ranked = ranked || record->alias == entry->alias;
            if (!ranked)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "tool has no search rank record: " + entry->alias};
        }
        for (auto record = merged.search_rank->records.cbegin();
             record != merged.search_rank->records.cend(); ++record) {
            if (std::ranges::find(merged.dispatch.aliases, record->alias,
                                  &execution::AliasEntry::alias) == merged.dispatch.aliases.end())
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "search rank record for an unknown tool: " + record->alias};
            impl->ranked_.push_back(record->alias);
        }
    }

    // Merge pure-native C++ tool registrations deterministically.
    std::uint64_t next_alias_token = merged.dispatch.aliases.size() + 1;
    std::uint64_t next_binding_token = merged.dispatch.bindings.size() + 1;
    bool any_indirect = false;
    for (auto entry = merged.dispatch.aliases.cbegin(); entry != merged.dispatch.aliases.cend();
         ++entry) {
        if (entry->mode == execution::Mode::indirect)
            any_indirect = true;
    }

    impl->native_specs_.reserve(options.native_tools.size());
    for (auto spec : transfer::Drain{std::exchange(options.native_tools, {})}) {
        if (!merged.resident_management && spec.requires_plugin_management)
            continue;
        if (spec.definition.name.empty() || spec.canonical.empty() ||
            (!replacing && !transfer::inspect(&spec.handler, [](auto const* handler) {
                return bool(*handler);
            }))) {
            return ToolHostError{ToolHostCode::invalid_manifest, "invalid native tool spec"};
        }
        if (spec.schedule == ToolSchedule::parallel)
            impl->parallel_.insert(spec.definition.name);
        if (spec.mode == execution::Mode::indirect)
            any_indirect = true;
        const bool provider_visible = (spec.mode == execution::Mode::direct);
        if (provider_visible) {
            merged.provider_tools.push_back(spec.definition);
            merged.surface.rows.push_back(
                {spec.definition.name, make_signature(&spec.definition), spec.definition.name});
        } else {
            merged.surface.rows.push_back(
                {spec.definition.name, make_signature(&spec.definition), ""});
        }
        merged.dispatch.bindings.push_back(
            {spec.canonical, std::string(execution::singleton), next_binding_token++});
        merged.dispatch.aliases.push_back({spec.definition.name, spec.canonical, spec.mode,
                                           provider_visible, next_alias_token++});
        ir::Json search_doc = {
            {"alias", spec.definition.name},
            {"domain", spec.domain},
            {"summary", spec.summary.empty() ? spec.definition.description : spec.summary},
            {"mode", spec.mode == execution::Mode::direct ? "direct" : "indirect"}};
        ir::Json contract_doc = {{"alias", spec.definition.name},
                                 {"canonical", spec.canonical},
                                 {"description", spec.definition.description},
                                 {"input_schema", spec.definition.input_schema}};
        std::string module = "native", space, family;
        if (spec.discovery) {
            auto const* facts = &*spec.discovery;
            if (facts->rank.alias != spec.definition.name || facts->rank.domain != spec.domain ||
                facts->rank.lower_alias != to_lower_ascii(spec.definition.name) ||
                facts->module.empty() ||
                (facts->name_space != "operation" && facts->name_space != "introspection") ||
                !facts->contract.is_object())
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "invalid native discovery record"};
            module.assign(facts->module);
            space.assign(facts->name_space);
            family.assign(facts->family);
            wire_json::replace(&search_doc, facts->contract);
            if (auto meta = search_doc.find("execution"); meta != search_doc.end()) {
                if (!meta->is_object() || meta->contains("lifecycle_access") ||
                    meta->contains("is_parallel_safe"))
                    return ToolHostError{ToolHostCode::invalid_manifest,
                                         "native scheduling belongs to ToolSchedule: " +
                                             spec.definition.name};
            }
            wire_json::put(&search_doc, "alias", spec.definition.name);
            wire_json::put(&search_doc, "purpose", spec.summary);
            wire_json::put(&search_doc, "domain", spec.domain);
            wire_json::put(&search_doc, "module_id", module);
            wire_json::put(&search_doc, "namespace", space);
            wire_json::put(&search_doc, "family", family);
            wire_json::put(&search_doc, "invocation_mode",
                           provider_visible ? "direct" : "indirect");
            wire_json::put(&search_doc, "input_contract", spec.definition.input_schema);
            if (merged.search_rank) {
                merged.search_rank->records.push_back(spec.discovery->rank);
                impl->ranked_.push_back(facts->rank.alias);
            }
        }
        merged.catalog.rows.push_back(
            {spec.definition.name, to_lower_ascii(spec.definition.name), spec.domain,
             transfer::move(space), transfer::move(family), transfer::move(module), spec.tags,
             search_doc.dump(), provider_visible ? make_signature(&spec.definition) : std::string{},
             contract_doc.dump()});
        impl->native_handlers_.emplace(spec.definition.name, std::exchange(spec.handler, {}));
        impl->native_specs_.push_back(transfer::move(spec));
    }

    if (!compile_success_hints(&merged, &impl->success_hints_))
        return ToolHostError{ToolHostCode::invalid_manifest, "missing next-tool input contract"};
    impl->discovery_builtins_ =
        options.expose_discovery_builtins || merged.expose_discovery_builtins || any_indirect;
    impl->snapshot_reader_builtin_ =
        options.expose_snapshot_reader || !impl->snapshot_root_.empty();
    auto const registered_direct = merged.provider_tools.size();
    using discovery_controls::Control;
    auto add_if_absent = [manifest = &merged, ranked = &impl->ranked_](
                             ir::ToolDefinition def, std::optional<Control> control) {
        if (std::ranges::find(manifest->provider_tools, def.name, &ir::ToolDefinition::name) !=
            manifest->provider_tools.end())
            return;
        if (control && manifest->search_rank) {
            auto entry = discovery_controls::describe(*control, def, make_signature(&def));
            ranked->push_back(entry.rank.alias);
            manifest->search_rank->records.push_back(std::exchange(entry.rank, {}));
            manifest->catalog.rows.push_back(transfer::move(entry).row);
        }
        manifest->provider_tools.push_back(transfer::move(def));
    };
    if (impl->discovery_builtins_) {
        add_if_absent(builtin_search_tools_def(), Control::search);
        add_if_absent(builtin_man_tool_def(), Control::manual);
        add_if_absent(builtin_call_tool_def(), Control::call);
    }
    if (impl->snapshot_reader_builtin_)
        add_if_absent(builtin_read_snapshot_def(), {});

    if (merged.search_rank) {
        execution::search::normalize(&impl->ranked_);
        impl->rank_.emplace(std::exchange(merged.search_rank, std::nullopt).value());
        if (impl->rank_->build_receipt().code != execution::CatalogCode::ok)
            return ToolHostError{ToolHostCode::invalid_manifest, "search rank manifest rejected"};
    }
    impl->guidance_.discovery = impl->discovery_builtins_;
    // Deterministic sorted order of provider_tools for prompt-cache prefix stability!
    std::ranges::sort(merged.provider_tools, {}, &ir::ToolDefinition::name);

    // Validate & freeze Surface, DispatchIndex, DiscoveryCatalog, and ir::ToolBatch!
    if (!merged.surface.rows.empty()) {
        impl->surface_.emplace(std::exchange(merged.surface, {}));
        if (impl->surface_->status().code != execution::SurfaceCode::ok) {
            return ToolHostError{ToolHostCode::surface_error,
                                 "frozen surface invalid: " + impl->surface_->status().alias};
        }
    }
    if (!merged.dispatch.aliases.empty() || !merged.dispatch.bindings.empty()) {
        impl->indirect_count_ = static_cast<std::size_t>(std::ranges::count(
            merged.dispatch.aliases, execution::Mode::indirect, &execution::AliasEntry::mode));
        if (merged.inspect_registry) {
            std::unordered_set<std::string_view> modules;
            for (auto row = merged.catalog.rows.cbegin(); row != merged.catalog.rows.cend(); ++row)
                modules.insert(row->module);
            auto direct = merged.provider_tools.size();
            auto indirect = impl->indirect_count_;
            auto builtin_count = direct - registered_direct;
            ir::Json snapshot = {
                {"registry_generation", merged.generation},
                {"module_count", modules.size()},
                {"capability_count", merged.dispatch.bindings.size() + builtin_count},
                {"tool_count", direct + indirect},
                {"native_tool_count", direct},
                {"search_only_tool_count", indirect}};
            if (!impl->native_handlers_
                     .emplace("inspect_execution_state",
                              [snapshot = transfer::move(snapshot)](
                                  ToolCallRequest request) -> ToolCallOutcome {
                                  if (!request.arguments.empty())
                                      return make_error_result(
                                          {request.call_id, request.tool_name}, "invalid_arguments",
                                          "inspect_execution_state expects empty arguments");
                                  return make_ok_result({request.call_id, request.tool_name},
                                                        snapshot);
                              })
                     .second)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "duplicate registry inspection handler"};
        }
        auto compiled = execution::DispatchIndex::compile(std::exchange(merged.dispatch, {}));
        if (auto* err = std::get_if<execution::Outcome>(&compiled)) {
            return ToolHostError{ToolHostCode::dispatch_error, std::string(err->diagnostic)};
        }
        impl->dispatch_.emplace(std::get<execution::DispatchIndex>(transfer::move(compiled)));
    }
    if (!merged.catalog.rows.empty() || !merged.catalog.domains.empty() ||
        merged.catalog.presentation) {
        if (!merged.catalog.presentation && merged.catalog.domains.empty())
            merged.catalog.domains.assign("[]");
        impl->catalog_.emplace(std::exchange(merged.catalog, {}));
        if (impl->catalog_->build_receipt().code != execution::CatalogCode::ok) {
            return ToolHostError{ToolHostCode::catalog_error, "discovery catalog invalid"};
        }
    }

    impl->direct_count_ = merged.provider_tools.size();
    if (!merged.provider_tools.empty()) {
        auto sealed = ir::NativeValues::seal_tools(transfer::move(merged).provider_tools);
        if (auto* err = std::get_if<ir::Error>(&sealed)) {
            return ToolHostError{ToolHostCode::seal_error, std::string(err->diagnostic)};
        }
        lease::access::make_rw(impl->frozen_tools_)
            .assign(std::get<ir::ToolBatch>(transfer::move(sealed)));
    }

    return impl;
}

Enqueue
NativeToolExecutionHost::submit_binding(ToolBindingWork work,
                                        std::function<void(ToolBindingOutcome)> finish) noexcept {
    if (!impl_->owner_.here() || !finish)
        return Enqueue::invalid;
    auto state = impl_->facet_owner_->access;
    if (!state->available() || !state->mounted())
        return Enqueue::closed;
    if (auto* change = std::get_if<ToolBindingChange>(&work)) {
        if (change->attach && management_ && management_->state->current &&
            management_->state->extension.owns(management_->state->current->target) &&
            state->active_invocations())
            return Enqueue::full;
        if (change->base != generation() || change->generation <= generation() ||
            change->provider.empty())
            return Enqueue::invalid;
    } else if (auto probe = std::get_if<ToolBindingProbe>(&work)) {
        if (!management_ || probe->generation != generation() || probe->provider.empty())
            return Enqueue::invalid;
        if (state->active_invocations())
            return Enqueue::full;
    } else {
        auto id = std::get<ToolBindingRelease>(work).generation;
        if (!id || id == generation() || state->pinned(id))
            return Enqueue::invalid;
    }
    return submit_lane(transfer::move(work), transfer::move(finish));
}

auto NativeToolExecutionHost::Management::Preference::apply() const -> PreferenceReply {
    auto write = [this]() -> pd::Status {
        if (!desired)
            return {pd::Code::unavailable};
        auto now = dialogue_timestamp();
        if (!now)
            return {pd::Code::unavailable};
        pd::Owner storage;
        if (auto configured = storage.configure_preferences(database); !configured.ok())
            return configured;
        if (!bundle_version.empty())
            return storage.set_bundle_preference(kind, id, bundle_version, *desired, *now);
        return storage
            .apply(pd::PreferenceSet{"plugin.enabled:" + id, transfer::move(now).value(),
                                     *desired ? "true" : "false"})
            .status;
    };
    auto status = write();
    if (desired) {
        if (status.extent != pd::Extent::unknown &&
            (!status.ok() || status.extent == pd::Extent::committed))
            return {status};
    }
    if (!bundle_version.empty()) {
        auto read = config::plugins::read(database);
        if (auto* fault = std::get_if<config::plugins::Fault>(&read))
            return {status, {}, fault->sqlite_code};
        auto const* records = &std::get<config::plugins::Snapshot>(read).bundles;
        for (auto item = records->cbegin(); item != records->cend(); ++item)
            if (item->id == id)
                return {status, item->enabled};
        return {status, default_enabled};
    }
    auto read = config::plugins::observe_first_party(database, id);
    if (auto* fault = std::get_if<config::plugins::Fault>(&read))
        return {status, {}, fault->sqlite_code};
    return {status, std::get<config::plugins::Preference>(read).enabled.value_or(default_enabled)};
}

template <class Work, class Result>
Enqueue NativeToolExecutionHost::submit_lane(Work work,
                                             std::function<void(Result)> finish) const noexcept {
    return impl_->submit_lane(transfer::move(work), transfer::move(finish));
}
template <class Work, class Result>
Enqueue
NativeToolExecutionHost::Impl::submit_lane(Work work,
                                           std::function<void(Result)> finish) const noexcept {
    auto state = facet_owner_->access;
    if (!state->available())
        return Enqueue::closed;
    struct Job : Completion<Job, Result> {
        using Base = Completion<Job, Result>;
        struct Input {
            Work work;
            void run(FacetAccess state, typename Base::Signal signal) noexcept {
                if constexpr (std::is_same_v<Work, ToolBindingWork> ||
                              std::is_same_v<Work, DeadlineWork> ||
                              std::is_same_v<Work, Management::ControlWork>) {
                    auto port =
                        port::create<port::Completion<Result>, typename Base::Reply>(signal);
                    if (!port) {
                        if constexpr (std::is_same_v<Work, DeadlineWork>)
                            return signal->replied(-1);
                        else if constexpr (std::is_same_v<Work, ToolBindingWork>)
                            return signal->replied(std::string("tool binding reply unavailable"));
                        else
                            return signal->replied({});
                    }
                    if constexpr (std::is_same_v<Work, ToolBindingWork>)
                        state->bind(std::exchange(work, {}), transfer::move(port));
                    else if constexpr (std::is_same_v<Work, DeadlineWork>)
                        state->deadline(work.generation, std::exchange(work.routes, {}),
                                        transfer::move(port));
                    else
                        state->control(work.generation, std::exchange(work.wire, {}),
                                       transfer::move(port));
                } else
                    signal->replied(work.apply());
            }
        } input;
        FacetAccess owner;
        std::function<void(Result)> finish;
        Job(FacetAccess state, Work task, std::function<void(Result)> reply)
            : input{transfer::move(task)}, owner(transfer::move(state)),
              finish(transfer::move(reply)) {}
        static void retire(uv_handle_t* raw) noexcept {
            auto* job = static_cast<Job*>(raw->data);
            auto guard = job->owner;
            {
                std::unique_ptr<Job> retired(job);
            }
            guard->complete();
        }
    };
    auto job = storage::try_owner<Job>(state, transfer::move(work), transfer::move(finish));
    if (!job)
        return Enqueue::full;
    if (!state->acquire())
        return Enqueue::closed;
    if (job->open(loop_, [](uv_async_t* handle) {
            auto* pending = static_cast<Job*>(handle->data);
            if (!pending->ready())
                return;
            auto complete = std::exchange(pending->finish, {});
            auto result = pending->take();
            uv_close(interop::uv_handle(handle), Job::retire);
            if (pending->owner->alive())
                complete(transfer::move(result));
        })) {
        job.reset();
        state->complete();
        return Enqueue::full;
    }
    auto* pending = job.release();
    flux_foundry::task_wrapper_sbo execute{ff_static::bind_once(
        [state, signal = pending->signal](auto input) noexcept {
            {
                auto writer = transfer::move(input);
                writer->run(state, signal);
            }
            signal->submitted();
        },
        lease::access::make_rw<lease::access::shared>(pending->input))};
    if (!state->submit(transfer::move(execute))) {
        uv_close(interop::uv_handle(&pending->async), Job::retire);
        return Enqueue::full;
    }
    return Enqueue::queued;
}

std::uint64_t NativeToolExecutionHost::parallel_generation(ReadToolCall call) const noexcept {
    if (!impl_->dispatch_ || !call->arguments.is_object() || call->check_arguments())
        return 0;
    auto alias = call->name;
    auto mode = execution::Mode::direct;
    if (alias == "call_tool") {
        if (!impl_->discovery_builtins_)
            return 0;

        bool named = call->arguments.contains("name");
        auto key = named ? "name" : "alias", args = named ? "args" : "arguments";
        if (!call->arguments.contains(key) || !call->arguments[key].is_string() ||
            call->arguments.size() != 1u + call->arguments.contains(args) ||
            (call->arguments.contains(args) && !call->arguments[args].is_object()))
            return 0;
        alias.assign(trim_whitespace(call->arguments[key].get<std::string>()));
        mode = execution::Mode::indirect;
    }
    if (!impl_->parallel_.contains(alias) || !impl_->dispatch_->resolve(alias, mode).outcome)
        return 0;
    return impl_->generation_;
}
std::uint64_t NativeToolExecutionHost::generation() const noexcept {
    return impl_->generation_;
}

std::optional<ToolHostError> NativeToolExecutionHost::publish_routes(
    std::uint64_t expected, ToolFacetManifest candidate, std::function<void(std::uint64_t)> retired,
    std::optional<port::Owner<TaskEventSource>> events) noexcept {
    if (!impl_->owner_.here() || !retired || !impl_->facet_owner_->facet ||
        impl_->facet_owner_->calls.closing() || expected != generation() ||
        candidate.generation <= expected)
        return ToolHostError{ToolHostCode::invalid_manifest, "stale or unavailable tool registry"};
    auto probes = std::exchange(candidate.idle_probes, {});
    auto managers = std::exchange(candidate.manager_pids, {});
    if (!candidate.dormant.empty() ||
        candidate.resident_management != impl_->resident_management_ ||
        candidate.manageable != impl_->manageable_)
        return ToolHostError{ToolHostCode::invalid_manifest, "plugin management ownership changed"};
    if (candidate.resident_recall != bool(impl_->bind_recall_) ||
        !std::ranges::is_permutation(candidate.resident_mutations, impl_->mutation_aliases_))
        return ToolHostError{ToolHostCode::invalid_manifest, "resident memory ownership changed"};

    NativeToolHostOptions options;
    options.expose_discovery_builtins = impl_->discovery_builtins_;
    options.expose_snapshot_reader = impl_->snapshot_reader_builtin_;
    options.max_inline_chars = impl_->max_inline_chars_;
    options.snapshot_root.assign(impl_->snapshot_root_);
    options.native_tools.assign(impl_->native_specs_.cbegin(), impl_->native_specs_.cend());
    auto controls = std::exchange(candidate.controls, {});
    auto assembled = Impl::assemble(transfer::move(candidate), transfer::move(options), true);
    if (std::holds_alternative<ToolHostError>(assembled))
        return std::get<ToolHostError>(transfer::move(assembled));
    auto next = std::get<std::unique_ptr<Impl>>(transfer::move(assembled));
    auto before = ir::tool_definitions(&impl_->frozen_tools_);
    auto after = ir::tool_definitions(&next->frozen_tools_);
    if (next->discovery_builtins_ != impl_->discovery_builtins_ ||
        !std::ranges::includes(before, after, {}, &ir::ToolDefinition::name,
                               &ir::ToolDefinition::name))
        return ToolHostError{ToolHostCode::surface_error, "new direct tool"};
    for (auto tool = before.begin(); tool != before.end(); ++tool) {
        auto active = std::ranges::find(after, tool->name, &ir::ToolDefinition::name);
        auto current =
            next->dispatch_ ? next->dispatch_->canonical(tool->name).canonical : std::string{};
        if (active == after.end()) {
            if (!current.empty())
                return ToolHostError{ToolHostCode::surface_error,
                                     "withdrawn direct tool name reused"};
            continue;
        }
        if (make_signature(&*tool) != make_signature(&*active) ||
            impl_->frozen_bindings_.find(tool->name)->second != current ||
            (!current.empty() &&
             !next->dispatch_->resolve(tool->name, execution::Mode::direct).outcome))
            return ToolHostError{ToolHostCode::surface_error, "direct tool contract changed"};
    }

    // All validation precedes libuv publication. No other callback can
    // enter this loop before the matching dispatch table is installed.
    auto* registry = management_ ? management_->state.get() : nullptr;
    if (registry && (registry->control_done || registry->review_pending))
        return ToolHostError{ToolHostCode::invalid_manifest, "plugin callback active"};
    if (events &&
        (!registry || !registry->current ||
         registry->current->target != registry->ports.task_events.plugin ||
         registry->current->candidate != next->generation_ || !registry->ports.task_events.sink))
        return ToolHostError{ToolHostCode::invalid_manifest, "unbound task event publication"};
    if (registry && !managers.empty() && !registry->clock && !management_->supervise(impl_->loop_))
        return ToolHostError{ToolHostCode::invalid_manifest, "manager watch unavailable"};
    // publish_controls invokes the barrier synchronously. All copies
    // observe the same single-use event change and its receipt.
    struct EventChange {
        std::optional<port::Owner<TaskEventSource>> source;
        int error{};
        LoopCommands<EventChange> commands{lease::access::make_rw(*this)};
        auto barrier(std::optional<lease::access::shared_access<Management const>> port) {
            return [pending = commands.port(), port] {
                return !port || pending->call<&EventChange::commit>(*port);
            };
        }
        bool commit(lease::access::shared_access<Management const> port) noexcept {
            if (source)
                error = port->change_events(std::exchange(source, std::nullopt).value());
            return error == 0;
        }
    } change{transfer::move(events)};
    auto commit_events =
        change.barrier(management_ ? std::optional{management_->continuation} : std::nullopt);
    if (!controls.empty() || (registry && !registry->controls.empty())) {
        if (!registry || !registry->current || !registry->ports.publish_controls ||
            !registry->ports.resolve_action || registry->current->candidate != next->generation_)
            return ToolHostError{ToolHostCode::invalid_manifest, "unbound plugin control update"};
        auto id = registry->current->target;
        auto prior = registry->controls.find(id);
        std::set<std::string> seen;
        std::optional<PluginCommands> replacement;
        for (auto group : transfer::Drain{transfer::move(controls)}) {
            auto existing = registry->controls.find(group.owner);
            if (!seen.insert(group.owner).second)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "duplicate plugin control owner"};
            if (group.owner == id) {
                if (prior != registry->controls.end() ||
                    group.binding_generation != next->generation_)
                    return ToolHostError{ToolHostCode::invalid_manifest,
                                         "unexpected plugin control generation"};
                replacement.emplace(transfer::move(group));
            } else if (existing == registry->controls.end() ||
                       existing->second.binding != group.binding_generation)
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "unrelated plugin control changed"};
        }
        for (auto registered = registry->controls.cbegin(); registered != registry->controls.cend();
             ++registered)
            if (registered->first != id && !seen.contains(registered->first))
                return ToolHostError{ToolHostCode::invalid_manifest,
                                     "unrelated plugin control missing"};
        auto update = transfer::move(replacement).value_or(PluginCommands{id, 0, 0, {}});
        if (prior != registry->controls.end())
            update.previous_mount = prior->second.mount;
        if (update.previous_mount || update.binding_generation) {
            auto review_slot = management_->review_slot(update.owner, update.actions);
            auto receipt = registry->ports.publish_controls(transfer::move(update), commit_events);
            if (receipt.code != execution::GateCode::ok && !change.error)
                return ToolHostError{ToolHostCode::facet_error,
                                     "plugin command publication refused"};
            if (!change.error) {
                if (receipt.mount)
                    registry->controls.emplace(
                        id,
                        Management::State::Grant{receipt.mount, next->generation_, review_slot});
                else
                    registry->controls.erase(id);
            }
        } else
            commit_events();
    } else
        commit_events();
    if (change.error)
        return ToolHostError{ToolHostCode::facet_error,
                             std::string("task event publication refused: ") +
                                 uv_strerror(change.error)};
    if (registry && registry->current && registry->current->switch_ticket) {
        if (!registry->extension.commit(*registry->current->switch_ticket))
            return ToolHostError{ToolHostCode::surface_error,
                                 "execution provider publication refused"};
        registry->current->switch_ticket.reset();
    }
    // Only no-fail moves from here. Keep the original frozen IR, service
    // callbacks, physical worker and resident handlers (including their state).
    next->loop_ = impl_->loop_;
    lease::access::make_rw(next->frozen_tools_).assign(std::exchange(impl_->frozen_tools_, {}));
    lease::access::make_rw(next->frozen_bindings_)
        .assign(std::exchange(impl_->frozen_bindings_, {}));
    next->direct_count_ = impl_->direct_count_;
    lease::access::make_rw(next->facet_owner_).assign(std::exchange(impl_->facet_owner_, {}));
    lease::access::make_rw(next->bind_recall_).assign(std::exchange(impl_->bind_recall_, {}));
    lease::access::make_rw(next->bind_mutation_).assign(std::exchange(impl_->bind_mutation_, {}));
    lease::access::make_rw(next->mutation_aliases_)
        .assign(std::exchange(impl_->mutation_aliases_, {}));
    for (auto spec = next->native_specs_.cbegin(); spec != next->native_specs_.cend(); ++spec)
        transfer::install(
            &next->native_handlers_.find(spec->definition.name)->second,
            std::exchange(impl_->native_handlers_.find(spec->definition.name)->second, {}));
    // Keep the old table alive through both possibly re-entrant notifications.
    auto previous = std::exchange(impl_, transfer::move(next));
    if (management_) {
        lease::access::make_rw(management_->state->probes).assign(transfer::move(probes));
        lease::access::make_rw(management_->state->managers).assign(transfer::move(managers));
    }
    if (deadline_changed_)
        deadline_changed_(impl_->service_deadline_);
    auto owner = impl_->facet_owner_->access;
    owner->retire(previous->generation_, transfer::move(retired));
    return {};
}

bool NativeToolExecutionHost::has_tools() const noexcept {
    return impl_ && bool(impl_->frozen_tools_);
}
std::size_t NativeToolExecutionHost::direct_tool_count() const noexcept {
    return impl_ ? impl_->direct_count_ : 0;
}
std::size_t NativeToolExecutionHost::indirect_tool_count() const noexcept {
    return impl_ ? impl_->indirect_count_ : 0;
}
prompt::ToolGuidance NativeToolExecutionHost::guidance() const {
    return impl_ ? impl_->guidance_ : prompt::ToolGuidance{};
}
ir::ToolBatch NativeToolExecutionHost::frozen_tools() const noexcept {
    return impl_ ? impl_->frozen_tools_ : ir::ToolBatch{};
}

bool NativeToolExecutionHost::begin_turn(std::string turn_id,
                                         std::optional<channel::UserRoute> route,
                                         channel::TaskDestinations destinations) noexcept {
    if (!impl_)
        return false;
    if (!impl_->facet_owner_ || !impl_->facet_owner_->facet)
        return true;
    return impl_->facet_owner_->facet->lifecycle(ToolFacetLifecycleKind::begin_turn,
                                                 transfer::move(turn_id), transfer::move(route),
                                                 transfer::move(destinations));
}
void NativeToolExecutionHost::seal_batch(std::string turn_id) noexcept {
    if (impl_ && impl_->facet_owner_ && impl_->facet_owner_->facet)
        (void)impl_->facet_owner_->facet->lifecycle(ToolFacetLifecycleKind::seal_batch,
                                                    transfer::move(turn_id), {}, {});
}
void NativeToolExecutionHost::interrupt_turn(std::string turn_id) noexcept {
    if (impl_ && impl_->facet_owner_ && impl_->facet_owner_->facet)
        (void)impl_->facet_owner_->facet->lifecycle(ToolFacetLifecycleKind::interrupt_turn,
                                                    transfer::move(turn_id), {}, {});
}
void NativeToolExecutionHost::end_turn(std::string turn_id) noexcept {
    auto state = impl_->facet_owner_->access;
    state->end_turn(transfer::move(turn_id));
}

std::function<Enqueue(PluginControlInput, std::string, PluginControlDone)>
NativeToolExecutionHost::control_port() const {
    if (!management_)
        return {};
    return [port = management_->continuation](PluginControlInput call, std::string text,
                                              PluginControlDone done) {
        return port->submit_control(transfer::move(call), transfer::move(text),
                                    transfer::move(done));
    };
}
// Only a mounted service's shared, confirmation-free review action may
// receive a tool operation. No command parser, human route or panel permit.
NativeToolExecutionHost::ReviewPort NativeToolExecutionHost::review_port() const {
    if (!management_)
        return {};
    return [port = management_->continuation](std::string owner, ir::Json args,
                                              PluginControlDone done, PluginControlDone preview) {
        return port->submit_review(transfer::move(owner), transfer::move(args),
                                   transfer::move(done), transfer::move(preview));
    };
}
Enqueue NativeToolExecutionHost::Management::submit_review(std::string owner, ir::Json args,
                                                           PluginControlDone done,
                                                           PluginControlDone preview) const {
    auto entry = state->controls.find(owner);
    auto registration = state->ports.control_reviews.find(owner);
    if (!done || entry == state->controls.end() || !entry->second.review_slot ||
        registration == state->ports.control_reviews.end())
        return Enqueue::closed;
    if (!state->replacement_job.empty() || state->current || state->control_done ||
        state->review_pending)
        return Enqueue::full;
    auto generation = state->host->generation();
    auto grant = entry->second;
    ir::Json request{{"owner", owner},
                     {"slot", grant.review_slot},
                     {"binding", grant.binding},
                     {"operation", "review_tool"},
                     {"arguments", transfer::move(args)}};
    auto input = request.dump();
    request.erase("arguments");
    lease::access::make_rw(state->control_done).assign(transfer::move(done));
    auto code = state->host->submit_lane<Management::ControlWork, std::string>(
        {generation, transfer::move(input)},
        ff_static::bind_once(
            [port = continuation, generation, owner = transfer::move(owner),
             kind = registration->second.kind](PendingControl pending, auto preview,
                                               std::string wire) {
                auto request = transfer::move(pending).request;
                auto value = ir::Json::parse(wire, nullptr, false);
                if (!port->current_generation(generation) || !value.is_object() ||
                    value.value("kind", ir::Json{}) != kind ||
                    value.value("scope", ir::Json{}) != owner ||
                    value.value("confirm", ir::Json{}) != false || !value.contains("args") ||
                    !value["args"].is_object() || value.contains("text_run") != bool(preview) ||
                    (preview && value.contains("review_request")))
                    return port->control_finish({false, "Review operation refused."});
                wire_json::put(&request, "operation", "execute");
                wire_json::put(&request, "action", transfer::move(value));
                port->execute_review(std::exchange(request, {}), std::exchange(preview, {}));
            },
            PendingControl{transfer::move(request)}, transfer::move(preview)));
    if (code != Enqueue::queued)
        lease::access::make_rw(state->control_done).assign(PluginControlDone{});
    return code;
}
NativeToolExecutionHost::DiscoverPlugins NativeToolExecutionHost::discoverer() const {
    if (!management_)
        return {};
    return [port = management_->continuation](std::vector<Discovery> rows) {
        return port->discover(transfer::move(rows));
    };
}
bool NativeToolExecutionHost::Management::discover(std::vector<Discovery> rows) const {
    if (rows.empty())
        return true;
    if (!state->replacement_job.empty() || state->current || state->review_pending ||
        state->control_done)
        return false;
    auto nodes = this->nodes();
    std::map<std::string, Management::Registration> additions;
    for (auto row = rows.begin(); row != rows.end(); ++row) {
        if (state->entries.contains(row->id) || additions.contains(row->id))
            return false;
        nodes.push_back({row->id, row->service.dependencies, {}, false});
        Management::Registration reg{
            false, row->enabled, {}, row->default_enabled, row->service.dependencies};
        reg.discovered.emplace(std::exchange(row->service, {}));
        additions.emplace(std::exchange(row->id, {}), transfer::move(reg));
    }
    namespace graph = config::plugin_dependency;
    auto plan = graph::plan({transfer::move(nodes), graph::Topological{}});
    if (plan.code != graph::Code::ok)
        return false;
    state->entries.merge(additions);
    lease::access::make_rw(state->order).assign(transfer::move(plan).values);
    return true;
}
NativeToolExecutionHost::AttachPlugin NativeToolExecutionHost::attacher() const {
    if (!management_)
        return {};
    return [port = management_->continuation](std::string id,
                                              std::function<void(ToolPluginReceipt)> done) {
        return port->defer_attachment(transfer::move(id), transfer::move(done));
    };
}
Enqueue
NativeToolExecutionHost::defer_attachment(std::string id,
                                          std::function<void(ToolPluginReceipt)> done) const {
    // Yield between batch items. A chain of synchronous refusals must
    // not recurse through the rest of the roster.
    return impl_->defer(ff_static::bind_once(
        [port = management_->continuation](auto id, auto done) {
            if (port->begin(std::exchange(id, {}), ToolPluginAction::attach, done) !=
                Enqueue::queued)
                done({false, false, false, false, 0, "Plugin attachment unavailable"});
        },
        transfer::move(id), transfer::move(done)));
}
NativeToolExecutionHost::Replacement NativeToolExecutionHost::replacement() const {
    if (!management_)
        return {};
    auto port = management_->continuation;
    return {
        [port](std::string job, std::string id) {
            return port->reserve_replacement(transfer::move(job), transfer::move(id));
        },
        [port](std::string job, std::string id, ToolPluginAction action, PluginChangeDone done) {
            if (job.empty() ||
                (action != ToolPluginAction::detach && action != ToolPluginAction::attach))
                return Enqueue::invalid;
            return port->begin(transfer::move(id), action, transfer::move(done),
                               transfer::move(job));
        },
        [port](std::string job) { return port->release_replacement(job); },
        [port](std::string job, std::string id) {
            return port->forget_replaced(job, transfer::move(id));
        }};
}
bool NativeToolExecutionHost::Management::reserve_replacement(std::string job,
                                                              std::string id) const {
    if (job.empty() || id.empty() || !state->replacement_job.empty() || state->current ||
        state->review_pending || state->control_done || state->unconfirmed.contains(id))
        return false;
    if (auto it = state->entries.find(id);
        it != state->entries.end() &&
        (it->second.source != pm::Source::third_party || !it->second.cleanup_error.empty()))
        return false;
    state->replacement_job.assign(transfer::move(job));
    state->replacement_id.assign(transfer::move(id));
    return true;
}
bool NativeToolExecutionHost::Management::release_replacement(std::string_view job) const {
    if (job.empty() || job != state->replacement_job || state->current)
        return false;
    state->replacement_job.clear();
    state->replacement_id.clear();
    return true;
}
bool NativeToolExecutionHost::Management::forget_replaced(std::string_view job,
                                                          std::string id) const {
    if (job.empty() || job != state->replacement_job || id != state->replacement_id ||
        state->current)
        return false;
    auto found = state->entries.find(id);
    if (found == state->entries.end())
        return true;
    auto* entry = &found->second;
    if (entry->source != pm::Source::third_party || !entry->channel_version.empty() ||
        entry->attached || !entry->cleanup_error.empty() || state->controls.contains(id) ||
        state->unconfirmed.contains(id))
        return false;
    state->entries.erase(found);
    std::erase(state->order, id);
    return true;
}
NativeToolExecutionHost::MembershipView NativeToolExecutionHost::memberships() const {
    if (!management_)
        return {};
    return [port = management_->continuation] { return port->snapshot(); };
}
PluginMemberships NativeToolExecutionHost::Management::snapshot() const {
    PluginMemberships result;
    for (auto row = state->entries.cbegin(); row != state->entries.cend(); ++row) {
        auto* entry = &row->second;
        auto revision =
            entry->channel_version.empty() ? entry->mount_generation : entry->channel_revision;
        result.emplace(row->first,
                       PluginMembership{entry->enabled,
                                        entry->attached,
                                        state->unconfirmed.contains(row->first),
                                        !entry->cleanup_error.empty(),
                                        entry->attached ? revision : 0,
                                        {entry->suspended_by.begin(), entry->suspended_by.end()},
                                        entry->channel_version,
                                        entry->source == pm::Source::third_party});
    }
    return result;
}
NativeToolExecutionHost::DetachedModules NativeToolExecutionHost::detached_modules() const {
    if (!management_)
        return {};
    return [port = management_->continuation] { return port->detached(); };
}
std::vector<std::string> NativeToolExecutionHost::Management::detached() const {
    std::vector<std::string> result;
    for (auto row = state->entries.cbegin(); row != state->entries.cend(); ++row)
        if (!row->second.attached)
            result.push_back(row->first);
    return result;
}
NativeToolExecutionHost::DeadlinePort
NativeToolExecutionHost::bind_deadline(std::function<void(bool)> changed) {
    if (!management_)
        return {};
    lease::access::make_rw(deadline_changed_).assign(transfer::move(changed));
    deadline_changed_(impl_->service_deadline_);
    return [port = management_->continuation](channel::TaskDestinations routes,
                                              std::function<void(int)> done) {
        return port->schedule_deadline(transfer::move(routes), transfer::move(done));
    };
}
Enqueue NativeToolExecutionHost::submit_deadline(channel::TaskDestinations routes,
                                                 std::function<void(int)> done) const noexcept {
    if (!management_ || !done || !impl_->owner_.here())
        return Enqueue::invalid;
    if (management_->state->current || management_->state->control_done)
        return Enqueue::full;
    const auto id = generation();
    auto owner = impl_->facet_owner_->access;
    owner->retain_deadline(id);
    auto code = submit_lane<DeadlineWork, int>(
        {id, transfer::move(routes)},
        ff_static::bind_once(
            [port = management_->continuation, owner, id](auto done, int delay) {
                // A review wake reads the same physical generation on a second FF
                // job. Retire the original pin only once that job has joined too.
                if (!port->current_generation(id))
                    return owner->release_deadline(id);
                port->review_deadline(id, delay,
                                      [port, owner, id, done = std::exchange(done, {})](int next) {
                                          owner->release_deadline(id);
                                          if (owner->alive() && port->current_generation(id))
                                              done(next);
                                      });
            },
            transfer::move(done)));
    if (code != Enqueue::queued)
        owner->release_deadline(id);
    return code;
}
Enqueue NativeToolExecutionHost::submit_control(PluginControlInput input, std::string text,
                                                PluginControlDone done) const noexcept {
    if (!management_ || !done || !impl_->owner_.here())
        return Enqueue::invalid;
    auto* registry = &*management_->state;
    auto prepared = std::holds_alternative<ConfirmedPluginAction>(input);
    auto command =
        prepared ? std::get<ConfirmedPluginAction>(transfer::move(input)).payload_
                 : PluginPreparedAction{std::get<PluginCommandCall>(transfer::move(input)), {}};
    auto call = std::exchange(command.source, {});
    auto grant = registry->controls.find(call.owner);
    if (grant == registry->controls.end() || grant->second.binding != call.binding_generation ||
        grant->second.mount != call.mount || !call.slot)
        return Enqueue::invalid;
    // Human control ingress already owns the idle route. Keep exclusive
    // access from parse through terminal delivery, even for shared handlers.
    // Deadline jobs also pin retirement but share this serial FF lane.
    // A control queues behind them and takes priority over a pending wake.
    if (!registry->replacement_job.empty() || registry->current || registry->control_done ||
        impl_->facet_owner_->active_invocations())
        return Enqueue::full;
    lease::access::make_rw(registry->control_done).assign(transfer::move(done));
    if (prepared) {
        management_->parsed_control(transfer::move(call), transfer::move(command).wire, true);
        return Enqueue::queued;
    }
    ir::Json request{{"operation", "parse"},
                     {"owner", call.owner},
                     {"binding", call.binding_generation},
                     {"slot", call.slot},
                     {"name", call.name},
                     {"argv", std::exchange(call.arguments, {})},
                     {"text", call.from_panel ? std::string{} : transfer::move(text)},
                     {"source", call.from_panel ? "interaction" : "channel"}};
    if (call.interaction_slot) {
        wire_json::put(&request, "operation", "interaction");
        wire_json::put(&request, "slot", call.interaction_slot);
        wire_json::put(&request, "key", call.interaction_key);
        wire_json::put(&request, "identity", call.interaction_id);
    }
    auto code = submit_lane<Management::ControlWork, std::string>(
        {generation(), request.dump()},
        ff_static::bind_once(
            [port = management_->continuation](auto request, std::string value) {
                port->parsed_control(transfer::move(request), transfer::move(value));
            },
            transfer::move(call)));
    if (code != Enqueue::queued)
        lease::access::make_rw(registry->control_done).assign(PluginControlDone{});
    return code;
}
Enqueue NativeToolExecutionHost::submit_call(ToolCallRequest request,
                                             std::function<void(ToolCallOutcome)> finish) noexcept {
    if (!impl_)
        return Enqueue::closed;
    if (!impl_->owner_.here())
        return Enqueue::invalid;
    if (management_ && management_->state->control_done && !management_->state->timer_control)
        return Enqueue::full;
    return impl_->submit(transfer::move(request), transfer::move(finish),
                         management_ ? std::optional{management_->continuation} : std::nullopt);
}

} // namespace pal::native_v1::bootstrap
