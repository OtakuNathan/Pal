#pragma once
#include <pal_native/transfer.hpp>
#include "tool_facet.hpp"

namespace pal::native_v1::bootstrap::discovery_controls {
// These are already dispatched by the host. Publish only the directory and
// rank projections, using the actual wire schema for each control.
struct Entry {
    execution::CatalogRow row;
    execution::search::Record rank;
};
enum class Control { call, manual, search };
using Words = execution::search::Words;
struct Guide {
    execution::search::Record rank;
    std::string_view description, use, avoid;
};
inline Guide describe_guide(std::string alias, Words alias_words, Words purpose_words,
                            Words objects, Words vocabulary, std::string_view purpose,
                            std::string_view use, std::string_view avoid) {
    Words action{alias_words.front()}, primary{purpose_words.front()};
    vocabulary.insert(vocabulary.end(), objects.begin(), objects.end());
    auto domain_base = purpose_words;
    domain_base.insert(domain_base.end(), vocabulary.begin(), vocabulary.end());
    execution::search::Record rank{.alias = alias,
                                   .lower_alias = alias,
                                   .domain = "execution",
                                   .alias_words = transfer::move(alias_words),
                                   .alias_action = transfer::move(action),
                                   .objects = transfer::move(objects),
                                   .vocabulary = transfer::move(vocabulary),
                                   .purpose = transfer::move(purpose_words),
                                   .primary = transfer::move(primary),
                                   .domain_base = transfer::move(domain_base)};

    return {transfer::move(rank), purpose, use, avoid};
}
inline Guide guide(Control control, std::string alias) {
    if (control == Control::call)
        return describe_guide(
            transfer::move(alias), {"call", "tool"},
            {"invoke", "one", "indirect", "capability", "by", "its", "exact", "alias"},
            {"tool", "tools", "capability", "capabilities", "alias", "aliases"}, {},
            "Invoke one indirect capability by its exact alias.",
            "Invoke a known indirect alias with the arguments you judge appropriate.",
            "For direct capabilities — they must be invoked directly and are rejected here.");
    if (control == Control::manual)
        return describe_guide(
            transfer::move(alias), {"man", "tool"},
            {"read", "the", "full", "capability", "contract", "for", "an", "execution",
             "capability", "by", "exact", "alias"},
            {"tool", "tools", "contract", "contracts", "capability", "capabilities"},
            {"schema", "definition", "inspect"},
            "Read the full capability contract for an execution capability by exact alias.",
            "When the capability contract is absent, changed, or insufficient for correct arguments and execution semantics. Reuse a valid contract already in context; do not read it before every call.",
            "Searching for capabilities by query (use search_tools). Browsing a domain directory (use search_tools with domain only).");
    return describe_guide(
        transfer::move(alias), {"search", "tools"},
        {"find", "callable", "tools", "by", "task", "or", "exact", "alias", "or", "browse", "their",
         "owner", "domains"},
        {"tool", "tools", "capability", "capabilities", "alias", "aliases"}, {},
        "Find callable tools by task or exact alias, or browse their owner domains.",
        "When a callable alias is unknown, use a short affirmative English query and its owner domain if known. Omit namespace unless you need a registry filter. Pass domain alone to browse, or no arguments to list domains. Review full candidate contracts against the task; invoke directly if suitable.",
        "When you already know a callable alias and its contract in context, or to repeat an unchanged search.");
}
inline Entry describe(Control control, ir::ToolDefinition def, std::string provider) {
    auto terms = guide(control, def.name);
    auto family = control == Control::call ? "exec" : "discovery";
    ir::Json effect =
        control == Control::call
            ? ir::Json{{"inherits", "target_alias"},
                       {"guidance",
                        "Use the target alias's execution semantics from its search hit or man_tool."}}
            : ir::Json{{"effect_kind", "none"},
                       {"idempotency", "idempotent"},
                       {"paging", "supported"},
                       {"retry_policy", "automatic"}};
    ir::Json hit = {{"alias", def.name},
                    {"module_id", "execution"},
                    {"domain", "execution"},
                    {"family", family},
                    {"namespace", "operation"},
                    {"tags", ir::Json::array()},
                    {"invocation_mode", "direct"},
                    {"execution", transfer::move(effect)},
                    {"purpose", terms.description},
                    {"use_when", terms.use},
                    {"do_not_use_when", terms.avoid},
                    {"input_contract", def.input_schema}};
    ir::Json contract = {
        {"alias", def.name}, {"description", def.description}, {"input_schema", def.input_schema}};
    return {{def.name,
             def.name,
             "execution",
             "operation",
             family,
             "execution",
             {},
             hit.dump(),
             transfer::move(provider),
             contract.dump()},
            transfer::move(terms).rank};
}
}
