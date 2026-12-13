#pragma once
#include "review_provider.hpp"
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
inline std::optional<Query> parse(Json args) {
    if (!args.is_object())
        return {};
    Query result;
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (it.key() == "limit") {
            if (!it->is_number_integer() || *it < 1 || *it > 50)
                return {};
            result.limit = it->get<int>();
        } else if (it.key() == "query" && it->is_string())
            result.query = it->get<std::string>();
        else if (it.key() == "mem_ref" && it->is_string())
            result.ref = it->get<std::string>();
        else
            return {};
    }
    return result;
}
// Same lexical order as the provider's FTS writer. ASCII requires no dictionary.
inline std::optional<Json> ascii_terms(std::string_view text) {
    Json terms = Json::array();
    std::set<std::string> seen;
    std::string token;
    auto emit = [&] {
        while (!token.empty() &&
               (token.back() == '.' || token.back() == '_' || token.back() == '-'))
            token.pop_back();
        if (!token.empty() && seen.insert(token).second)
            terms.push_back(token);
        token.clear();
    };
    for (unsigned char c : text) {
        if (c >= 128)
            return {};
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            token += char(c);
        else if (c == '.' || c == '_' || c == '-') {
            if (!token.empty())
                token += char(c);
        } else
            emit();
    }
    emit();
    return terms;
}
inline std::optional<Json> terms(Json texts, ArchiveTokenizer tokenize) {
    Json rows = Json::array(), batch = Json::array();
    std::vector<std::size_t> positions;
    for (auto& value : texts) {
        auto local = ascii_terms(value.get_ref<std::string const&>());
        if (local)
            rows.push_back(std::move(*local));
        else {
            positions.push_back(rows.size());
            batch.push_back(std::move(value));
            rows.push_back(nullptr);
        }
    }
    if (batch.empty())
        return rows;
    if (!tokenize)
        return {};
    auto reply = Json::parse(tokenize(batch.dump()), nullptr, false);
    if (!reply.is_array() || reply.size() != positions.size())
        return {};
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (!reply[i].is_array())
            return {};
        for (auto const& word : reply[i]) {
            if (!word.is_string())
                return {};
            auto const& term = word.get_ref<std::string const&>();
            if (term.empty() || term.find('"') != term.npos || term.find('\0') != term.npos)
                return {};
        }
        rows[positions[i]] = std::move(reply[i]);
    }
    return rows;
}
inline Json phrases(Json words) {
    Json queries = Json::array();
    if (words.empty())
        return queries;
    std::set<std::string> seen;
    auto add = [&](std::size_t start, std::size_t size) {
        std::string phrase = "\"";
        for (std::size_t i = 0; i < size; ++i) {
            if (i)
                phrase += ' ';
            phrase += words[start + i].get_ref<std::string const&>();
        }
        phrase += '"';
        if (seen.insert(phrase).second)
            queries.push_back(std::move(phrase));
    };
    add(0, words.size());
    if (words.size() == 1)
        return queries;
    for (std::size_t size : {4, 3, 2})
        for (std::size_t i = 0; i + size <= words.size(); ++i)
            add(i, size);
    std::string any;
    for (auto const& term : words) {
        if (!any.empty())
            any += " OR ";
        any += '"' + term.get<std::string>() + '"';
    }
    queries.push_back(std::move(any));
    return queries;
}
inline std::optional<std::string> lexical(std::string raw) {
    auto doc = display::parse(raw);
    if (!doc || doc->kind != display::Kind::object)
        return {};
    std::string text;
    for (auto key : {"title", "summary", "search_text", "rendered"}) {
        auto it = std::ranges::find(doc->keys, key);
        if (it == doc->keys.end())
            continue;
        auto const& node = doc->children[it - doc->keys.begin()];
        if (node.kind == display::Kind::constant && node.text == "None")
            continue;
        if (node.kind != display::Kind::string)
            return {};
        if (!text.empty())
            text += '\n';
        text += node.text;
    }
    return text;
}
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
    auto fail = [&](std::string code, bool invalid = false,
                    archive::Receipt receipt = {}) -> ToolCallOutcome {
        result.ok = false;
        result.status = "error";
        result.effect = invalid ? ir::Effect::not_started : ir::Effect::none;
        out.receipt = InvocationReceipt{
            invalid ? InvocationKind::rejected : InvocationKind::failed, *result.effect,
            invalid ? execution::Retry::correct_input : execution::Retry::safe};
        Json error{{"error_code", code}, {"retry", invalid ? "correct_input" : "safe"}};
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
    auto query = parse(std::move(request.arguments));
    if (!query)
        return fail("invalid_arguments", true);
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
        auto tokens = terms(std::move(texts), std::move(binding->tokenize));
        if (!tokens)
            return fail("archive_tokenization_failed");
        for (std::size_t i = 0; i < rows.size(); ++i)
            rows[i].push_back(std::move((*tokens)[i + 1]));
        payload["terms"] = std::move((*tokens)[0]);
        payload["queries"] = phrases(payload["terms"]);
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
