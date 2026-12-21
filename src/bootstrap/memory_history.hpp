#include "../history/revision_text.hpp"
#pragma once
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
            result.query = it->get<std::string>();
        } else if (it.key() == "mem_ref") {
            if (!it->is_string())
                return "mem_ref must be a string";
            result.ref = it->get<std::string>();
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
    for (auto& raw : rows) {
        auto row = Json::parse(raw, nullptr, false);
        if (!row.is_array() || row.size() != 5 || !row[2].is_string() || !row[3].is_string() ||
            !row[4].is_string())
            return {};
        auto successors = Json::parse(row[3].get<std::string>(), nullptr, false);
        if (!successors.is_array() ||
            !std::ranges::all_of(successors, [](auto const& value) { return value.is_string(); }))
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
            auto& key = parsed->keys[i];
            if (key == "original_index")
                continue;
            auto const& node = parsed->children[i];
            if (comma)
                body += ',';
            comma = true;
            body += Json(key).dump() + ":";
            body.append(document, node.first, node.last - node.first);
        }
        body += R"(},"historical":true,"reason":)" + row[4].dump() + R"(,"successors":)" +
                successors.dump() + "}";
    }
    body += "]}";
    return display::canonical_json(body);
}
inline ToolCallOutcome execute(ToolCallRequest request, std::optional<Binding> binding) {
    ToolCallResult out;
    out.provider_id = "builtin:memory";
    auto& result = out.result.value;
    result.name = "read_memory_history";
    result.call_id = std::move(request.call_id);
    auto fail = [&](std::string code, bool invalid = false, archive::Receipt receipt = {},
                    std::string_view detail = {}) -> ToolCallOutcome {
        result.ok = false;
        result.status = "error";
        result.effect = invalid ? ir::Effect::not_started : ir::Effect::none;
        out.receipt = InvocationReceipt{
            invalid ? InvocationKind::rejected : InvocationKind::failed, *result.effect,
            invalid ? execution::Retry::correct_input : execution::Retry::safe};
        out.failure_advice = ToolCallResult::FailureAdvice{
            code,
            invalid ? "Correct the indicated history arguments before retrying."
            : code == "archive_tokenization_failed"
                ? "If you already know the mem_ref, use it without a text query. Otherwise report the tokenizer failure."
                : "Ask the user to check the memory archive before retrying this read."};
        Json error{{"error_code", code}, {"retry", invalid ? "correct_input" : "safe"}};
        if (!detail.empty())
            error["message"] = detail;
        if (receipt.stage != archive::Stage::complete) {
            error["stage"] = static_cast<int>(receipt.stage);
            error["system"] = receipt.system;
            error["sqlite"] = receipt.sqlite;
            error["cleanup"] = receipt.cleanup;
        }
        out.result.structured_json = error.dump();
        result.content = code == "archive_unavailable" ? "No memory archive is available."
                                                       : *out.result.structured_json;
        return std::move(out);
    };
    auto parsed = parse(std::move(request.arguments));
    if (auto detail = std::get_if<std::string_view>(&parsed))
        return fail("invalid_arguments", true, {}, *detail);
    auto* query = &std::get<Query>(parsed);
    if (!binding)
        return fail("archive_unavailable");
    Json payload = {{"deleted", Json::array()}};
    auto operation = archive::Operation::history;
    if (!query->ref.empty())
        payload["ref"] = std::move(query->ref);
    else {
        operation = archive::Operation::search;
        auto snapshot = binding->read(archive::Operation::pending, nullptr);
        if (snapshot.stage != archive::Stage::complete)
            return fail("archive_snapshot_failed", false, std::move(snapshot));
        Json rows = Json::array(), texts = Json::array({std::move(query->query)});
        for (auto& raw : snapshot.rows) {
            auto row = Json::parse(raw, nullptr, false);
            if (!row.is_array() || row.size() != 5 || !row[2].is_string())
                return fail("invalid_revision");
            auto text = lexical(row[2].get<std::string>());
            if (!text)
                return fail("invalid_revision");
            texts.push_back(std::move(*text));
            rows.push_back(std::move(row));
        }
        auto tokens = memory::search_terms::terms(std::move(texts), std::move(binding->tokenize));
        if (!tokens)
            return fail("archive_tokenization_failed");
        for (std::size_t i = 0; i < rows.size(); ++i)
            rows[i].push_back(std::move((*tokens)[i + 1]));
        payload["terms"] = std::move((*tokens)[0]);
        payload["queries"] = Json::array();
        for (auto& query : memory::search_terms::weighted(payload["terms"]))
            payload["queries"].push_back(std::move(query.first));
        payload["rows"] = std::move(rows);
        payload["limit"] = query->limit;
    }
    auto receipt = binding->read(operation, std::move(payload));
    if (receipt.stage != archive::Stage::complete)
        return fail("archive_read_failed", false, std::move(receipt));
    auto rendered = present(std::move(receipt.rows));
    if (!rendered)
        return fail("invalid_revision");
    result.ok = true;
    result.status = "ok";
    result.effect = ir::Effect::none;
    result.content = "Historical memory originals:\n" + *rendered;
    // Archive documents may contain integers wider than the IR number type.
    // Keep the exact document once in content (or its normal spill snapshot).
    // Re-parsing a second copy as structured IR would reject a valid turn.
    out.receipt = InvocationReceipt{InvocationKind::complete, ir::Effect::none};
    return out;
}
inline NativeToolSpec declaration(std::function<std::optional<Binding>()> bind) {
    NativeToolSpec tool;
    tool.definition.name = "read_memory_history";
    tool.canonical = "op_memory_history";
    tool.domain = "memory";
    tool.mode = execution::Mode::indirect;
    tool.definition.description = tool.summary =
        "Explicitly read archived original memories and successor references.";
    tool.definition.input_schema = {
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
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"read", "memory", "history"};
    rank.alias_action = rank.primary = {"read"};
    rank.objects = {"history", "histories", "memory", "memories"};
    rank.vocabulary = {"history",  "archived", "revision", "revisions", "version",
                       "versions", "previous", "old",      "successor", "superseded"};
    rank.domain_base = rank.purpose = {"explicitly", "read",      "archived",  "original",
                                       "memories",   "successor", "references"};
    rank.intent_doc = {"read", "previous", "versions", "of", "a", "memory"};
    rank.intents = {{rank.intent_doc, {"read"}}};
    tool.discovery = NativeDiscovery{
        "memory",
        "operation",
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
          "Current recall lacks historical details or a memory reference has been replaced."},
         {"do_not_use_when",
          "Do not treat historical results as current facts or install them into L2 HOT."}}};
    tool.handler =
        NativeToolPreparation{[bind = std::move(bind)](ToolCallRequest request) -> NativeToolWork {
            return [binding = bind(), request = std::move(request)]() mutable {
                return execute(std::move(request), std::move(binding));
            };
        }};
    return tool;
}
}
