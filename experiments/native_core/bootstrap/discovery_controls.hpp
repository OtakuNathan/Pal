#pragma once
#include "tool_facet.hpp"

namespace pal::native_v1::bootstrap::discovery_controls {
// These are already dispatched by the host. Publish only the directory and
// rank projections, using the actual wire schema for each control.
struct Entry {
    execution::CatalogRow row;
    execution::search::Record rank;
};
enum class Control { call, manual, search };
inline Entry describe(Control control, ir::ToolDefinition def, std::string provider) {
    execution::search::Record rank;
    rank.alias = rank.lower_alias = def.name;
    rank.domain = "execution";
    rank.objects = {"tool", "tools", "capability", "capabilities", "alias", "aliases"};
    std::string purpose, use, avoid;
    std::string family = control == Control::call ? "exec" : "discovery";
    ir::Json effect = {{"effect_kind", "none"},
                       {"idempotency", "idempotent"},
                       {"lifecycle_access", "shared"},
                       {"paging", "supported"},
                       {"retry_policy", "automatic"}};
    switch (control) {
    case Control::call:
        rank.alias_words = {"call", "tool"};
        rank.purpose = {"invoke", "one", "indirect", "capability", "by", "its", "exact", "alias"};
        purpose = "Invoke one indirect capability by its exact alias.";
        use = "Invoke a known indirect alias with the arguments you judge appropriate.";
        avoid = "For direct capabilities — they must be invoked directly and are rejected here.";
        effect = {{"inherits", "target_alias"},
                  {"guidance",
                   "Use the target alias's execution semantics from its search hit or man_tool."}};
        break;
    case Control::manual:
        rank.alias_words = {"man", "tool"};
        rank.objects = {"tool", "tools", "contract", "contracts", "capability", "capabilities"};
        rank.vocabulary = {"schema", "definition", "inspect"};
        rank.purpose = {"read", "the",       "full",       "capability", "contract", "for",
                        "an",   "execution", "capability", "by",         "exact",    "alias"};
        purpose = "Read the full capability contract for an execution capability by exact alias.";
        use =
            "When the capability contract is absent, changed, or insufficient for correct arguments and execution semantics. Reuse a valid contract already in context; do not read it before every call.";
        avoid =
            "Searching for capabilities by query (use search_tools). Browsing a domain directory (use search_tools with domain only).";
        break;
    case Control::search:
        rank.alias_words = {"search", "tools"};
        rank.purpose = {"find",  "callable", "tools",  "by",    "task",  "or",     "exact",
                        "alias", "or",       "browse", "their", "owner", "domains"};
        purpose = "Find callable tools by task or exact alias, or browse their owner domains.";
        use =
            "When a callable alias is unknown, use a short affirmative English query and its owner domain if known. Omit namespace unless you need a registry filter. Pass domain alone to browse, or no arguments to list domains. Review full candidate contracts against the task; invoke directly if suitable.";
        avoid =
            "When you already know a callable alias and its contract in context, or to repeat an unchanged search.";
        break;
    }
    rank.alias_action = {rank.alias_words.front()};
    rank.primary = {rank.purpose.front()};
    rank.vocabulary.insert(rank.vocabulary.end(), rank.objects.begin(), rank.objects.end());
    rank.domain_base = rank.purpose;
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    ir::Json hit = {{"alias", def.name},
                    {"module_id", "execution"},
                    {"domain", "execution"},
                    {"family", family},
                    {"namespace", "operation"},
                    {"tags", ir::Json::array()},
                    {"invocation_mode", "direct"},
                    {"execution", std::move(effect)},
                    {"purpose", std::move(purpose)},
                    {"use_when", std::move(use)},
                    {"do_not_use_when", std::move(avoid)},
                    {"input_contract", def.input_schema}};
    ir::Json contract = {{"alias", def.name},
                         {"description", def.description},
                         {"input_schema", std::move(def.input_schema)}};
    return {{def.name,
             def.name,
             "execution",
             "operation",
             std::move(family),
             "execution",
             {},
             hit.dump(),
             std::move(provider),
             contract.dump()},
            std::move(rank)};
}
}
