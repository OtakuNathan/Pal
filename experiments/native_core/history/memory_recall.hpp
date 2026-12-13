#pragma once
#include "memory_recall_facet.hpp"
#include "../persistence/legacy_display.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/text_trim.hpp"
#include <algorithm>
#include <charconv>
#include <optional>

namespace pal::native_v1::memory::recall {
using Json = ir::Json;
namespace display = persistence::legacy_display;
enum class Code { ok, invalid_version, invalid_query, provider_refused, invalid_receipt };
struct Input {
    std::string active_provider, provider, mem_ref, level, task_id, view;
    std::vector<std::string> queries, topic_scope;
    std::optional<std::string> kind;
    int limit{5};
};
struct Receipt {
    Code code{};
    std::string structured, text, diagnostic;
};
inline Receipt failure(Code code, std::string message) {
    return {code, {}, {}, std::move(message)};
}
inline std::optional<Query> prepare(Input input) {
    auto provider = text::strip(input.provider.empty() ? std::move(input.active_provider)
                                                       : std::move(input.provider));
    auto task = text::strip(std::move(input.task_id));
    auto view = text::strip(std::move(input.view));
    std::ranges::transform(view, view.begin(), [](unsigned char ch) {
        return ch >= 'A' && ch <= 'Z' ? char(ch - 'A' + 'a') : char(ch);
    });
    if (input.limit == 0)
        input.limit = 5;
    if (input.limit < 1 || input.limit > 10)
        return {};
    auto scope = task.empty() ? "" : "task";
    return Query{std::move(provider),
                 text::strip(std::move(input.mem_ref)),
                 input.level.empty() ? "warm" : std::move(input.level),
                 std::move(task),
                 view == "origin" ? "origin" : "summary",
                 scope,
                 std::move(input.queries),
                 std::move(input.topic_scope),
                 std::move(input.kind),
                 input.limit};
}
// Local non-escaping borrows of the detached receipt's owning parse tree.
inline display::Node const* field(display::Node const& node, std::string_view name) {
    auto found = std::ranges::find(node.keys, name);
    return found == node.keys.end() ? nullptr : &node.children[found - node.keys.begin()];
}
inline bool truth(display::Node const* node, std::string_view source) {
    if (!node)
        return false;
    switch (node->kind) {
    case display::Kind::string:
        return !node->text.empty();
    case display::Kind::array:
    case display::Kind::object:
        return !node->children.empty();
    case display::Kind::constant:
        return node->text == "True";
    case display::Kind::number: {
        auto raw = source.substr(node->first, node->last - node->first);
        auto mantissa = raw.substr(0, raw.find_first_of("eE"));
        return mantissa.find_first_of("123456789") != mantissa.npos;
    }
    }
    return false;
}
inline std::optional<std::string> stringify(display::Node const& node, std::string_view source) {
    if (node.kind == display::Kind::string)
        return node.text;
    return display::render(node, source);
}
inline std::optional<std::string> first_text(display::Node const& node, std::string_view source,
                                             std::initializer_list<std::string_view> names) {
    for (auto name : names) {
        auto value = field(node, name);
        if (truth(value, source))
            return stringify(*value, source);
    }
    return std::string{};
}
inline Receipt project(Query query, FacetReply reply) {
    if (!reply.accepted)
        return failure(Code::provider_refused, std::move(reply.diagnostic));
    if (reply.provider != query.provider)
        return failure(Code::invalid_receipt, "memory recall provider identity mismatch");
    // Validate structure without coercing arbitrary-width opaque metadata to
    // binary64; only the specific display fields are inspected.
    if (!std::holds_alternative<ir::JsonObjectMembers>(
            ir::split_json_object_strict(reply.metadata)) ||
        !std::holds_alternative<ir::JsonObjectMembers>(
            ir::split_json_object_strict("{\"hits\":" + reply.hits + "}")))
        return failure(Code::invalid_receipt, "invalid memory recall provider JSON");
    auto hits = display::parse(reply.hits);
    auto metadata = display::parse(reply.metadata);
    if (!hits || hits->kind != display::Kind::array || !metadata ||
        metadata->kind != display::Kind::object)
        return failure(Code::invalid_receipt, "invalid memory recall provider payload");
    auto provider = query.provider.empty() ? "unknown" : query.provider;
    std::string output =
        "<recalled_memories view=\"" + query.view + "\">\nprovider_id: " + provider;
    bool incomplete = false;
    for (auto name : {"degraded", "degraded_reason", "backend_error", "error"})
        incomplete |= truth(field(*metadata, name), reply.metadata);
    if (incomplete)
        output +=
            "\nRecall incomplete: some retrieval sources are unavailable; returned matches may be partial. Inspect memory health for diagnostics.";
    if (!query.mem_ref.empty()) {
        auto lookup = field(*metadata, "lookup_status");
        auto status =
            lookup ? stringify(*lookup, reply.metadata) : std::optional<std::string>{"unavailable"};
        if (!status)
            return failure(Code::invalid_receipt, "invalid recall lookup status");
        output += "\nmem_ref: " + query.mem_ref + "; lookup_status: " + *status;
        auto successors = field(*metadata, "successors");
        if (truth(successors, reply.metadata)) {
            if (successors->kind != display::Kind::array)
                return failure(Code::invalid_receipt, "invalid recall successors");
            output += "\nsuccessors: ";
            bool first = true;
            for (auto const& item : successors->children) {
                if (item.kind != display::Kind::string)
                    return failure(Code::invalid_receipt, "invalid recall successor");
                if (!first)
                    output += ", ";
                first = false;
                output += item.text;
            }
        }
    }
    Json previews = Json::array();
    bool visible = false;
    const bool origin = query.view == "origin";
    for (auto const& hit : hits->children) {
        if (hit.kind != display::Kind::object)
            return failure(Code::invalid_receipt, "invalid recall hit");
        auto ref = first_text(hit, reply.hits, {"mem_ref", "document_id"});
        auto body = origin ? first_text(hit, reply.hits, {"search_text", "rendered", "summary"})
                           : first_text(hit, reply.hits, {"summary", "rendered", "search_text"});
        if (!ref || !body)
            return failure(Code::invalid_receipt, "invalid recall hit display value");
        *ref = text::strip(std::move(*ref));
        Json preview = Json::object();
        if (!ref->empty())
            preview["mem_ref"] = *ref;
        if (!body->empty())
            preview[origin ? "search_text" : "summary"] = *body;
        previews.push_back(std::move(preview));
        if (!ref->empty() && !body->empty()) {
            visible = true;
            output += "\n[" + *ref + "]: " + *body;
        }
    }
    if (!visible && query.mem_ref.empty())
        output += incomplete ? "\nNo memories returned; recall may be incomplete."
                             : "\nNo matching memories returned.";
    output += "\n</recalled_memories>";
    std::string structured = Json{
        {"provider_id", provider},
        {"view", query.view},
        {"queries", std::move(query.queries)},
        {"topic_scope", std::move(query.topic_scope)},
        {"hit_count", hits->children.size()},
        {"hits_preview",
         std::move(previews)}}.dump();
    if (!metadata->children.empty()) {
        structured.pop_back();
        structured += ",\"metadata\":" + reply.metadata + "}";
    }
    return {Code::ok, std::move(structured), std::move(output), {}};
}
template <class Facet> Receipt run(Input input, Facet facet) {
    auto query = prepare(std::move(input));
    if (!query)
        return failure(Code::invalid_query, "invalid memory recall limit");
    auto reply = facet(*query);
    return project(std::move(*query), std::move(reply));
}
}
