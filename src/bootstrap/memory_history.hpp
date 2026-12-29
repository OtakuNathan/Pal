#include "pal_native/bind_once.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../history/revision_text.hpp"
#pragma once
#include "../include/pal_native/static_flow.hpp"
#include "builtin_tool_reply.hpp"
#include "review_provider.hpp"
#include "../history/search_terms.hpp"
#include "tool_facet.hpp"
#include "../history/revision_archive.hpp"
#include "../persistence/legacy_display.hpp"

namespace pal::native_v1::bootstrap::memory_history {
namespace archive = memory::revision_archive;
namespace display = persistence::legacy_display;
using Json = ir::Json;
struct Binding {
    std::string root, provider, generation;
    ArchiveTokenizer tokenize;
    archive::Receipt read(archive::Operation operation, Json payload) const {
        return archive::run(root, static_cast<unsigned>(operation), generation, payload.dump(), {},
                            provider);
    }
};
struct Query {
    std::string ref, query;
    int limit = 8;
};
inline std::variant<Query, std::string_view> parse(Json args) {
    if (!args.is_object())
        return "arguments must be an object";
    Query result;
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (it.key() == "limit") {
            if (!it->is_number_integer() || *it < 1 || *it > 50)
                return "limit must be an integer from 1 to 50";
            result.limit = it->get<int>();
        } else if (it.key() == "query") {
            if (!it->is_string())
                return "query must be a string";
            result.query.assign(it->get<std::string>());
        } else if (it.key() == "mem_ref") {
            if (!it->is_string())
                return "mem_ref must be a string";
            result.ref.assign(it->get<std::string>());
        } else
            return "unexpected argument; accepted fields: query, mem_ref, limit";
    }
    return result;
}
using memory::revision_text::lexical;
// Preserve arbitrary-width integers in opaque document fields.
inline std::optional<std::string> present(std::vector<std::string> rows) {
    std::string body = R"({"historical":true,"items":[)";
    bool first = true;
    for (auto raw = rows.begin(); raw != rows.end(); ++raw) {
        auto row = Json::parse(*raw, nullptr, false);
        if (!row.is_array() || row.size() != 5 || !row[2].is_string() || !row[3].is_string() ||
            !row[4].is_string())
            return {};
        auto successors = Json::parse(row[3].get<std::string>(), nullptr, false);
        if (!successors.is_array() || !std::ranges::all_of(successors, &Json::is_string))
            return {};
        auto document = row[2].get<std::string>();
        auto parsed = display::parse(document);
        if (!parsed || parsed->kind != display::Kind::object)
            return {};
        if (!first)
            body += ',';
        first = false;
        body += R"({"document":{)";
        bool comma = false;
        for (std::size_t i = 0; i < parsed->keys.size(); ++i) {
            auto* key = &parsed->keys[i];
            if (*key == "original_index")
                continue;
            auto const* node = &parsed->children[i];
            if (comma)
                body += ',';
            comma = true;
            body += Json(*key).dump() + ":";
            body.append(document, node->first, node->last - node->first);
        }
        body += R"(},"historical":true,"reason":)" + row[4].dump() + R"(,"successors":)" +
                successors.dump() + "}";
    }
    body += "]}";
    return display::canonical_json(body);
}
inline ToolCallOutcome execute(ToolCallRequest request, std::optional<Binding> binding) {
    BuiltinToolReply output{"builtin:memory", std::exchange(request.call_id, {}),
                            "read_memory_history"};
    auto fail = [output](std::string code, bool invalid, archive::Receipt receipt,
                         std::string_view detail) -> ToolCallOutcome {
        InvocationReceipt outcome{invalid ? InvocationKind::rejected : InvocationKind::failed,
                                  invalid ? ir::Effect::not_started : ir::Effect::none,
                                  invalid ? execution::Retry::correct_input
                                          : execution::Retry::safe};
        auto advice = ToolCallResult::FailureAdvice{
            code,
            invalid ? "Correct the indicated history arguments before retrying."
            : code == "archive_tokenization_failed"
                ? "If you already know the mem_ref, use it without a text query. Otherwise report the tokenizer failure."
                : "Ask the user to check the memory archive before retrying this read."};
        Json error{{"error_code", code}, {"retry", invalid ? "correct_input" : "safe"}};
        if (!detail.empty())
            wire_json::put(&error, "message", detail);
        if (receipt.stage != archive::Stage::complete) {
            wire_json::put(&error, "stage", static_cast<int>(receipt.stage));
            wire_json::put(&error, "system", receipt.system);
            wire_json::put(&error, "sqlite", receipt.sqlite);
            wire_json::put(&error, "cleanup", receipt.cleanup);
        }
        std::optional<std::string> display;
        if (code == "archive_unavailable")
            display.emplace("No memory archive is available.");
        return output.structured(outcome, error.dump(), transfer::move(display),
                                 transfer::move(advice));
    };
    auto parsed = parse(transfer::move(request).arguments);
    if (std::holds_alternative<std::string_view>(parsed))
        return fail("invalid_arguments", true, {}, std::get<std::string_view>(parsed));
    auto* query = &std::get<Query>(parsed);
    if (!binding)
        return fail("archive_unavailable", false, {}, {});
    Json payload = {{"deleted", Json::array()}};
    auto operation = archive::Operation::history;
    if (!query->ref.empty())
        wire_json::put(&payload, "ref", std::exchange(query->ref, {}));
    else {
        operation = archive::Operation::search;
        auto snapshot = binding->read(archive::Operation::pending, nullptr);
        if (snapshot.stage != archive::Stage::complete)
            return fail("archive_snapshot_failed", false, transfer::move(snapshot), {});
        Json rows = Json::array(), texts = Json::array({std::exchange(query->query, {})});
        for (auto raw = snapshot.rows.begin(); raw != snapshot.rows.end(); ++raw) {
            auto row = Json::parse(*raw, nullptr, false);
            if (!row.is_array() || row.size() != 5 || !row[2].is_string())
                return fail("invalid_revision", false, {}, {});
            auto text = lexical(row[2].get<std::string>());
            if (!text)
                return fail("invalid_revision", false, {}, {});
            texts.push_back(*transfer::move(text));
            rows.push_back(transfer::move(row));
        }
        auto tokens = memory::search_terms::terms(transfer::move(texts),
                                                  std::exchange(binding->tokenize, {}));
        if (!tokens)
            return fail("archive_tokenization_failed", false, {}, {});
        for (std::size_t i = 0; i < rows.size(); ++i)
            rows[i].push_back(std::exchange((*tokens)[i + 1], {}));
        wire_json::put(&payload, "terms", std::exchange((*tokens)[0], {}));
        wire_json::put(&payload, "queries", Json::array());
        for (auto term : transfer::Drain{memory::search_terms::weighted(payload["terms"])})
            payload["queries"].push_back(transfer::move(term).first);
        wire_json::put(&payload, "rows", transfer::move(rows));
        wire_json::put(&payload, "limit", query->limit);
    }
    auto receipt = binding->read(operation, transfer::move(payload));
    if (receipt.stage != archive::Stage::complete)
        return fail("archive_read_failed", false, transfer::move(receipt), {});
    auto rendered = present(transfer::move(receipt).rows);
    if (!rendered)
        return fail("invalid_revision", false, {}, {});
    // Archive documents may contain integers wider than the IR number type.
    // Keep the exact document once in content (or its normal spill snapshot).
    // Re-parsing a second copy as structured IR would reject a valid turn.
    return output.text({InvocationKind::complete, ir::Effect::none},
                       "Historical memory originals:\n" + *rendered);
}
inline NativeToolSpec declaration(std::function<std::optional<Binding>()> bind) {
    std::string alias = "read_memory_history";
    auto description = "Explicitly read archived original memories and successor references.";
    ir::Json schema{
        {"type", "object"},
        {"additionalProperties", false},
        {"properties",
         {{"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 50}, {"default", 8}}},
          {"query", {{"type", "string"}, {"default", ""}}},
          {"mem_ref",
           {{"type", "string"},
            {"default", ""},
            {"description",
             "Exact fact:/case: reference returned by recall_memory, remember_memory, update_memory or an archive result; never invent an ID. When nonempty, directly reads history and ignores query/limit; omit for archive search."}}}}}};
    auto prepare = NativeToolPreparation{
        [bind = transfer::move(bind)](ToolCallRequest request) -> NativeToolWork {
            return ff_static::bind_once(
                [](auto request, auto binding) {
                    return execute(transfer::move(request), transfer::move(binding));
                },
                transfer::move(request), bind());
        }};
    NativeToolSpec tool{ToolSchedule::serial,
                        {alias, description, transfer::move(schema)},
                        "op_memory_history",
                        "memory",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank = execution::search::Record{
        .alias = alias,
        .lower_alias = alias,
        .domain = tool.domain,
        .alias_words = {"read", "memory", "history"},
        .alias_action = {"read"},
        .objects = {"history", "histories", "memory", "memories"},
        .vocabulary = {"history", "archived", "revision", "revisions", "version", "versions",
                       "previous", "old", "successor", "superseded"},
        .purpose = {"explicitly", "read", "archived", "original", "memories", "successor",
                    "references"},
        .primary = {"read"},
        .intents = {{{"read", "previous", "versions", "of", "a", "memory"}, {"read"}}}};
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    for (std::size_t i = 0; i < rank.intents.size(); ++i)
        rank.intent_doc.insert(rank.intent_doc.end(), rank.intents[i].words.begin(),
                               rank.intents[i].words.end());
    tool.discovery.emplace(NativeDiscovery{
        "memory",
        "operation",
        "",
        transfer::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "local_read"},
           {"idempotency", "idempotent"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          "Current recall lacks historical details or a memory reference has been replaced."},
         {"do_not_use_when",
          "Do not treat historical results as current facts or install them into L2 HOT."}}});
    return tool;
}
}
