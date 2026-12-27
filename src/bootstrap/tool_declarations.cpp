#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "pal_native/read_range.hpp"
#include "../include/pal_native/transfer.hpp"
#include "tool_declarations.hpp"
#include "../prompt/layout.hpp"
#include <cctype>
#include <limits>

namespace pal::native_v1::bootstrap {
namespace {
bool string_array(ir::Json const* values) {
    return read_range::all(values->begin(), values->end(),
                           [](ir::Json const* item) { return item->is_string(); });
}
std::string tool_lower_ascii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (char ch : input)
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    return out;
}
// The facet publishes the rank manifest as JSON arrays in the same positional
// shape the Portal converter reads from the legacy Python tuple.
using RankWords = execution::search::Words;
bool parse_rank_words_into(ir::Json const* value, RankWords* target, std::string* error) {
    if (!value->is_array()) {
        error->assign("search rank word list must be an array");
        return false;
    }
    target->reserve(value->size());
    for (auto item = value->cbegin(); item != value->cend(); ++item) {
        if (!item->is_string()) {
            error->assign("search rank word must be a string");
            return false;
        }
        target->push_back(item->get<std::string>());
    }
    return true;
}
std::variant<execution::search::Policy, std::string> parse_rank_policy(ir::Json const* value) {
    if (!value->is_array() || value->size() != 8)
        return std::string("search rank policy must be an array of 8 fields");
    execution::search::Policy policy;
    RankWords* fields[] = {&policy.stop,
                           &policy.actions,
                           &policy.modifiers,
                           &policy.inspection_actions,
                           &policy.inspection_context,
                           &policy.domains,
                           &policy.negations};
    for (std::size_t i = 0; i < std::size(fields); ++i) {
        std::string error;
        if (!parse_rank_words_into(&(*value)[i], fields[i], &error))
            return error;
    }
    if (!(*value)[7].is_array())
        return std::string("search rank fuzzy groups must be an array");
    for (auto group = (*value)[7].cbegin(); group != (*value)[7].cend(); ++group) {
        RankWords words;
        std::string error;
        if (!parse_rank_words_into(&*group, &words, &error))
            return error;
        policy.fuzzy_groups.push_back(transfer::move(words));
    }
    return policy;
}
std::variant<execution::search::Record, std::string> parse_rank_record(ir::Json const* value) {
    if (!value->is_array() || value->size() != 14)
        return std::string("search rank record must be an array of 14 fields");
    execution::search::Record record;
    std::string* labels[] = {&record.alias, &record.lower_alias, &record.domain};
    for (std::size_t i = 0; i < std::size(labels); ++i) {
        if (!(*value)[i].is_string())
            return std::string("search rank record label must be a string");
        labels[i]->assign((*value)[i].get<std::string>());
    }
    RankWords* fields[] = {&record.alias_words, &record.alias_action, &record.objects,
                           &record.vocabulary,  &record.scope,        &record.purpose,
                           &record.primary,     &record.domain_base,  &record.intent_doc};
    for (std::size_t i = 0; i < std::size(fields); ++i) {
        std::string error;
        if (!parse_rank_words_into(&(*value)[i + std::size(labels)], fields[i], &error))
            return error;
    }
    if (!(*value)[12].is_array() || !(*value)[13].is_array())
        return std::string("search rank rules and intents must be arrays");
    for (auto rule = (*value)[12].cbegin(); rule != (*value)[12].cend(); ++rule) {
        if (!rule->is_array() || rule->size() != 3)
            return std::string("search rank rule must be an array of 3 word lists");
        execution::search::Rule parsed;
        RankWords* targets[3] = {&parsed.requires_any, &parsed.terms, &parsed.domain_terms};
        for (std::size_t i = 0; i < 3; ++i) {
            std::string error;
            if (!parse_rank_words_into(&(*rule)[i], targets[i], &error))
                return error;
        }
        record.rules.push_back(transfer::move(parsed));
    }
    for (auto intent = (*value)[13].cbegin(); intent != (*value)[13].cend(); ++intent) {
        if (!intent->is_array() || intent->size() != 2)
            return std::string("search rank intent must be an array of 2 word lists");
        execution::search::Intent parsed;
        std::string error;
        if (!parse_rank_words_into(&(*intent)[0], &parsed.words, &error) ||
            !parse_rank_words_into(&(*intent)[1], &parsed.leading, &error))
            return error;
        record.intents.push_back(transfer::move(parsed));
    }
    return record;
}
std::variant<execution::search::Manifest, std::string> parse_search_rank(ir::Json const* value) {
    if (!value->is_array() || value->size() != 3)
        return std::string("search rank manifest must be [generation, policy, records]");
    if (!(*value)[0].is_number_unsigned() || !(*value)[0].get<std::uint64_t>())
        return std::string("search rank generation must be a positive integer");
    auto policy = parse_rank_policy(&(*value)[1]);
    if (std::holds_alternative<std::string>(policy))
        return std::get<std::string>(transfer::move(policy));
    if (!(*value)[2].is_array())
        return std::string("search rank records must be an array");
    execution::search::Manifest manifest{
        (*value)[0].get<std::uint64_t>(),
        std::get<execution::search::Policy>(transfer::move(policy)),
        {}};
    manifest.records.reserve((*value)[2].size());
    for (auto row = (*value)[2].cbegin(); row != (*value)[2].cend(); ++row) {
        auto record = parse_rank_record(&*row);
        if (std::holds_alternative<std::string>(record))
            return std::get<std::string>(transfer::move(record));
        manifest.records.push_back(std::get<execution::search::Record>(transfer::move(record)));
    }
    return manifest;
}
}
std::variant<DeclaredTools, std::string> parse_tool_facet_manifest(std::string raw) {
    auto doc = ir::Json::parse(raw, nullptr, false);
    if (doc.is_discarded())
        return std::string("invalid tool facet manifest JSON");
    if (!doc.is_object() || !doc.contains("ok") || !doc["ok"].is_boolean() ||
        !doc["ok"].get<bool>()) {
        auto err = doc.is_object() && doc.contains("error") && doc["error"].is_string()
                       ? doc["error"].get<std::string>()
                       : std::string("tool facet describe refused");
        return err;
    }
    ToolFacetManifest manifest;
    execution::admission::Table rules;
    if (!doc.contains("generation") || !doc["generation"].is_number_unsigned() ||
        !doc["generation"].get<std::uint64_t>())
        return std::string("invalid tool facet generation");
    manifest.generation = doc["generation"].get<std::uint64_t>();
    if (auto guides = doc.find("developer_guides"); guides != doc.end()) {
        if (!guides->is_array() || guides->size() > 64)
            return std::string("invalid developer guide list");
        for (auto guide = (*guides).cbegin(); guide != (*guides).cend(); ++guide) {
            if (!guide->is_object() || guide->size() != 4 || !guide->contains("priority") ||
                !(*guide)["priority"].is_number_unsigned() ||
                (*guide)["priority"].get<std::uint64_t>() > 100)
                return std::string("invalid developer guide");
            for (auto key : {"section", "title", "text"})
                if (!guide->contains(key) || !(*guide)[key].is_string() ||
                    (*guide)[key].get_ptr<const std::string*>()->empty() ||
                    (*guide)[key].get_ref<std::string const&>().size() > 16384 ||
                    (*guide)[key].get_ref<std::string const&>().find('\0') != std::string::npos)
                    return std::string("invalid developer guide text");
            auto section = (*guide)["section"].get<std::string>();
            auto allowed = std::ranges::any_of(
                prompt::sections, [section = std::string_view(section)](auto item) {
                    return item.name == section && item.region == prompt::Region::developer &&
                           section != "persona";
                });
            if (!allowed)
                return std::string("invalid developer guide placement");
            manifest.guides.push_back(
                {transfer::move(section), (*guide)["title"].get<std::string>(),
                 (*guide)["text"].get<std::string>(), (*guide)["priority"].get<std::int64_t>()});
        }
    }
    if (doc.contains("service_deadline")) {
        if (!doc["service_deadline"].is_boolean())
            return std::string("invalid service deadline flag");
        manifest.service_deadline = doc["service_deadline"].get<bool>();
    }
    if (doc.contains("turn_destinations")) {
        if (!doc["turn_destinations"].is_boolean())
            return std::string("invalid turn destination flag");
        manifest.turn_destinations = doc["turn_destinations"].get<bool>();
    }
    if (doc.contains("deadline_writes")) {
        if (!manifest.service_deadline || !doc["deadline_writes"].is_array())
            return std::string("invalid service deadline writes");
        for (auto alias = (doc["deadline_writes"]).cbegin(),
                  alias_end = (doc["deadline_writes"]).cend();
             alias != alias_end; ++alias) {
            if (!alias->is_string() || alias->get_ptr<const std::string*>()->empty())
                return std::string("invalid service deadline alias");
            manifest.deadline_writes.push_back(alias->get<std::string>());
        }
    }
    if (doc.contains("controls")) {
        if (!doc["controls"].is_array())
            return std::string("invalid controls");
        for (auto group = (doc["controls"]).cbegin(), group_end = (doc["controls"]).cend();
             group != group_end; ++group) {
            if (!group->is_object() || !group->contains("owner") ||
                !(*group)["owner"].is_string() || !group->contains("binding") ||
                !(*group)["binding"].is_number_unsigned() || !group->contains("commands") ||
                !(*group)["commands"].is_array() || !group->contains("actions") ||
                !(*group)["actions"].is_array())
                return std::string("invalid plugin controls");
            PluginCommands controls{(*group)["owner"].get<std::string>(),
                                    0,
                                    (*group)["binding"].get<std::uint64_t>(),
                                    {}};
            if (!group->contains("interactions") || !(*group)["interactions"].is_array())
                return std::string("invalid plugin interactions");
            for (auto key = ((*group)["interactions"]).cbegin(),
                      key_end = ((*group)["interactions"]).cend();
                 key != key_end; ++key) {
                if (!key->is_string())
                    return std::string("invalid plugin interaction key");
                controls.interactions.push_back(key->get<std::string>());
            }
            for (auto row = ((*group)["commands"]).cbegin(),
                      row_end = ((*group)["commands"]).cend();
                 row != row_end; ++row) {
                for (auto key : {"name", "usage", "description", "label", "interaction"})
                    if (!row->contains(key) || !(*row)[key].is_string())
                        return std::string("invalid plugin command");
                if (!row->contains("confirm") || !(*row)["confirm"].is_boolean() ||
                    !row->contains("public") || !(*row)["public"].is_boolean() ||
                    !row->contains("aliases") || !(*row)["aliases"].is_array() ||
                    !string_array(&(*row)["aliases"]))
                    return std::string("invalid plugin command flags");
                controls.declarations.push_back(
                    {{(*row)["name"].get<std::string>(), (*row)["usage"].get<std::string>(),
                      (*row)["description"].get<std::string>(), (*row)["public"].get<bool>()},
                     (*row)["aliases"].get<std::vector<std::string>>(),
                     controls.declarations.size() + 1,
                     (*row)["label"].get<std::string>(),
                     (*row)["interaction"].get<std::string>(),
                     (*row)["confirm"].get<bool>()});
            }
            for (auto row = ((*group)["actions"]).cbegin(), row_end = ((*group)["actions"]).cend();
                 row != row_end; ++row) {
                if (!row->contains("kind") || !(*row)["kind"].is_string() ||
                    !row->contains("maintenance") || !(*row)["maintenance"].is_boolean() ||
                    !row->contains("access") ||
                    ((*row)["access"] != "shared" && (*row)["access"] != "exclusive"))
                    return std::string("invalid plugin action");
                controls.actions.push_back(
                    {(*row)["kind"].get<std::string>(), controls.actions.size() + 1,
                     (*row)["access"] == "shared" ? execution::GateMode::shared
                                                  : execution::GateMode::exclusive,
                     (*row)["maintenance"].get<bool>()});
            }
            if (controls.owner.empty() || !controls.binding_generation ||
                controls.binding_generation > manifest.generation ||
                (controls.declarations.empty() && controls.actions.empty() &&
                 controls.interactions.empty()))
                return std::string("invalid control generation");
            manifest.controls.push_back(transfer::move(controls));
        }
    }
    if (doc.contains("dormant")) {
        if (!doc["dormant"].is_array())
            return std::string("invalid dormant declarations");
        for (auto row = (doc["dormant"]).cbegin(), row_end = (doc["dormant"]).cend();
             row != row_end; ++row) {
            if (!row->is_object() || row->size() != 4 || !row->contains("input_schema") ||
                !(*row)["input_schema"].is_object())
                return std::string("invalid dormant schema");
            for (auto key : {"alias", "canonical", "description"})
                if (!row->contains(key) || !(*row)[key].is_string() ||
                    (*row)[key].get_ptr<const std::string*>()->empty())
                    return std::string("invalid dormant tool declaration");
            ir::ToolDefinition def;
            def.name.assign((*row)["alias"].get<std::string>());
            def.description.assign((*row)["description"].get<std::string>());
            wire_json::replace(&def.input_schema, (*row)["input_schema"]);
            manifest.dormant.push_back(
                {transfer::move(def), (*row)["canonical"].get<std::string>()});
        }
    }
    if (doc.contains("manageable")) {
        if (!doc["manageable"].is_array())
            return std::string("invalid plugin management roster");
        for (auto name = (doc["manageable"]).cbegin(), name_end = (doc["manageable"]).cend();
             name != name_end; ++name) {
            if (!name->is_string())
                return std::string("invalid plugin management target");
            manifest.manageable.push_back(name->get<std::string>());
        }
    }
    if (auto slot = doc.find("execution_extension"); slot != doc.end()) {
        if (!slot->is_object())
            return std::string("invalid execution extension");
        for (auto key : {"id", "host", "offered"})
            if (!slot->contains(key) || !(*slot)[key].is_string())
                return std::string("invalid execution extension declaration");
        auto* extension = &manifest.extension.emplace();
        extension->id.assign((*slot)["id"].get<std::string>());
        extension->host.assign((*slot)["host"].get<std::string>());
        extension->offered.assign((*slot)["offered"].get<std::string>());
        auto rows = ir::Json::parse(extension->host, nullptr, false);
        if (!rows.is_array() || rows.empty() || extension->host.size() > 1048576 ||
            extension->offered.size() > 1048576)
            return std::string("invalid extension surface");
        for (auto row = rows.cbegin(); row != rows.cend(); ++row) {
            if (!row->is_object() || !row->contains("alias") || !(*row)["alias"].is_string())
                return std::string("invalid extension direct tool");
            extension->direct.push_back((*row)["alias"].get<std::string>());
        }
    }
    if (auto probes = doc.find("idle_probes"); probes != doc.end()) {
        if (!probes->is_object())
            return std::string("invalid idle declarations");
        for (auto [id, aliases] : probes->items()) {
            if (!aliases.is_array() || aliases.empty() ||
                std::ranges::find(manifest.manageable, id) == manifest.manageable.end())
                return std::string("invalid idle owner");
            for (auto name = aliases.cbegin(); name != aliases.cend(); ++name) {
                if (!name->is_string() || name->get_ptr<const std::string*>()->empty())
                    return std::string("invalid idle alias");
                manifest.idle_probes[id].push_back(name->get<std::string>());
            }
        }
    }
    if (auto owners = doc.find("manager_pids"); owners != doc.end()) {
        if (!owners->is_object())
            return std::string("invalid manager bindings");
        for (auto [id, value] : owners->items()) {
            if (!value.is_number_unsigned() || value.get<std::uint64_t>() <= 1 ||
                value.get<std::uint64_t>() > std::numeric_limits<int>::max() ||
                std::ranges::find(manifest.manageable, id) == manifest.manageable.end())
                return std::string("invalid manager attachment");
            manifest.manager_pids.emplace(id, value.get<int>());
        }
    }
    manifest.dispatch.generation = manifest.generation;
    manifest.catalog.generation = manifest.generation;
    manifest.catalog.domains.assign("[]");
    if (!doc.contains("expose_discovery_builtins") ||
        !doc["expose_discovery_builtins"].is_boolean())
        return std::string("invalid tool discovery flag");
    manifest.expose_discovery_builtins = doc["expose_discovery_builtins"].get<bool>();
    if (!doc.contains("tools") || !doc["tools"].is_array())
        return std::string("invalid tool facet declarations");
    std::uint64_t alias_token = 1, binding_token = 1;
    for (auto item = (doc["tools"]).cbegin(), item_end = (doc["tools"]).cend(); item != item_end;
         ++item) {
        if (!item->is_object() || !item->contains("alias") || !(*item)["alias"].is_string() ||
            !item->contains("canonical") || !(*item)["canonical"].is_string()) {
            return std::string("tool facet entry missing alias or canonical");
        }
        auto alias = (*item)["alias"].get<std::string>();
        auto canonical = (*item)["canonical"].get<std::string>();
        if (!item->contains("mode") || !(*item)["mode"].is_string())
            return std::string("missing tool visibility");
        auto mode_str = (*item)["mode"].get<std::string>();
        if (mode_str != "direct" && mode_str != "indirect")
            return std::string("invalid tool visibility");
        for (auto key : {"namespace", "family", "module_id"})
            if (item->contains(key) && !(*item)[key].is_string())
                return std::string("invalid search classification");
        auto space = item->value("namespace", std::string{});
        auto family = item->value("family", std::string{});
        auto module_id = item->value("module_id", std::string("python"));
        auto mode = mode_str == "indirect" ? execution::Mode::indirect : execution::Mode::direct;
        const bool provider_visible = (mode == execution::Mode::direct);
        if (!item->contains("requires_approval") || !(*item)["requires_approval"].is_boolean() ||
            !item->contains("consent") || !(*item)["consent"].is_string())
            return std::string("missing tool authorization declaration");
        auto consent = execution::admission::mode((*item)["consent"].get<std::string>());
        if (!consent)
            return std::string("invalid consent mode");
        execution::admission::Rule rule{canonical, mode_str,
                                        (*item)["requires_approval"].get<bool>(), *consent};
        if (!scheduling_valid(&*item))
            return "invalid is_parallel_safe or lifecycle_access for " + alias;
        if ((*item)["is_parallel_safe"] == true && !rule.restricted() &&
            !item->contains("isolated_transform") &&
            !(item->contains("resident_management") && (*item)["resident_management"] == true) &&
            !(item->contains("resident_mutation") && (*item)["resident_mutation"] == true) &&
            !(item->contains("resident_recall") && (*item)["resident_recall"] == true) &&
            !(item->contains("inspect_registry") && (*item)["inspect_registry"] == true))
            manifest.parallel.insert(alias);
        if (rule.restricted()) {
            for (auto key : {"resident_recall", "resident_management", "resident_mutation",
                             "inspect_registry"})
                if (item->contains(key) && (*item)[key] == true)
                    return std::string("plugin authority cannot guard a resident-only route");
        }
        if (!rules.emplace(alias, transfer::move(rule)).second)
            return std::string("duplicate tool authorization");

        if (item->contains("isolated_transform")) {
            auto const* limits = &(*item)["isolated_transform"];
            if (provider_visible || !limits->is_object() || limits->size() != 2 ||
                !limits->contains("output_tokens") ||
                !(*limits)["output_tokens"].is_number_unsigned() ||
                !limits->contains("temperature") || !(*limits)["temperature"].is_number())
                return std::string("invalid isolated transform policy");
            manifest.transform_routes.push_back({alias,
                                                 canonical,
                                                 {(*limits)["output_tokens"].get<std::uint64_t>(),
                                                  (*limits)["temperature"].get<double>()}});
        }
        if (item->contains("resident_management")) {
            if (!(*item)["resident_management"].is_boolean())
                return std::string("invalid management flag");
            if ((*item)["resident_management"].get<bool>()) {
                if ((*item)["lifecycle_access"] != "exclusive" || manifest.resident_management ||
                    provider_visible || alias != "manage_plugin" ||
                    canonical != "op_plugin_mgmt_manage" || module_id != "plugins" ||
                    space != "operation" || family != "management" ||
                    item->contains("isolated_transform"))
                    return std::string("invalid plugin management declaration");
                manifest.resident_management = true;
            }
        }
        if (item->contains("resident_mutation")) {
            if (!(*item)["resident_mutation"].is_boolean())
                return std::string("invalid resident mutation flag");
            if ((*item)["resident_mutation"].get<bool>()) {
                bool known = (alias == "remember_memory" && canonical == "op_memory_write") ||
                             (alias == "update_memory" && canonical == "op_memory_update") ||
                             (alias == "forget_memory" && canonical == "op_memory_delete");
                if (!known || !provider_visible || space != "operation" || module_id != "memory")
                    return std::string("invalid resident memory route");
                manifest.resident_mutations.push_back(alias);
            }
        }
        if (item->contains("resident_recall")) {
            if (!(*item)["resident_recall"].is_boolean())
                return std::string("invalid resident recall flag");
            if ((*item)["resident_recall"].get<bool>()) {
                if (manifest.resident_recall || !provider_visible || alias != "recall_memory" ||
                    canonical != "op_memory_recall" || space != "operation" ||
                    module_id != "memory")
                    return std::string("invalid resident recall route");
                manifest.resident_recall = true;
            }
        }
        if (item->contains("inspect_registry")) {
            if (!(*item)["inspect_registry"].is_boolean())
                return std::string("invalid registry inspection flag");
            if ((*item)["inspect_registry"].get<bool>()) {
                if (manifest.inspect_registry || provider_visible ||
                    alias != "inspect_execution_state" || canonical != "intro_module_exec_show" ||
                    space != "introspection" || module_id != "execution")
                    return std::string("invalid registry inspection route");
                manifest.inspect_registry = true;
            }
        }
        for (auto key : {"description", "domain", "summary"})
            if (!item->contains(key) || !(*item)[key].is_string())
                return std::string("invalid tool description");
        if (!item->contains("input_schema") || !(*item)["input_schema"].is_object())
            return std::string("invalid tool schema");
        if (auto purpose = item->find("context_purpose"); purpose != item->end()) {
            if (*purpose == "prompt_context")
                manifest.context_purposes.emplace(alias, ContentPurpose::prompt_context);
            else if (*purpose != "tool_output")
                return std::string("invalid tool context purpose");
        }
        if (auto tag = item->find("echo_tag"); tag != item->end()) {
            if (!tag->is_string())
                return std::string("invalid channel echo tag");
            auto const* name = &tag->get_ref<std::string const&>();
            if (name->empty() || name->size() > 64 ||
                name->find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") !=
                    std::string::npos ||
                !manifest.echo_tags.emplace(alias, *name).second)
                return std::string("invalid channel echo declaration");
        }
        if (auto hints = item->find("next_tool_hints"); hints != item->end()) {
            if (!hints->is_array() || hints->empty())
                return std::string("invalid next-tool hints");
            std::vector<ToolFacetManifest::FollowUp> links;
            for (auto hint = (*hints).cbegin(); hint != (*hints).cend(); ++hint) {
                // Older packages included a signature. Accept its wire shape but never trust it.
                if (!hint->is_object() || hint->size() != 2U + hint->contains("signature") ||
                    (hint->contains("signature") && !(*hint)["signature"].is_string()))
                    return std::string("invalid next-tool hint shape");
                for (auto key : {"name", "use_when"})
                    if (!hint->contains(key) || !(*hint)[key].is_string() ||
                        (*hint)[key].get_ref<std::string const&>().find_first_not_of(" \t\r\n") ==
                            std::string::npos)
                        return std::string("invalid next-tool hint field");
                auto name = (*hint)["name"].get<std::string>();
                if (name == alias || name.size() > 64 ||
                    name.find_first_not_of(
                        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                        name.npos ||
                    std::ranges::find(links, name, &ToolFacetManifest::FollowUp::name) !=
                        links.end())
                    return std::string("invalid next-tool relation");
                links.push_back({transfer::move(name), (*hint)["use_when"].get<std::string>()});
            }
            if (!manifest.success_hints.emplace(alias, transfer::move(links)).second)
                return std::string("duplicate next-tool hints");
        }
        auto desc = (*item)["description"].get<std::string>();
        auto domain = (*item)["domain"].get<std::string>();
        auto summary = (*item)["summary"].get<std::string>();
        auto schema = (*item)["input_schema"];
        if (!item->contains("tags") || !(*item)["tags"].is_array())
            return std::string("invalid tool tags");
        std::vector<std::string> tags;
        for (auto t = ((*item)["tags"]).cbegin(), t_end = ((*item)["tags"]).cend(); t != t_end;
             ++t) {
            if (!t->is_string())
                return std::string("invalid tool tag");
            tags.push_back(t->get<std::string>());
        }
        ir::ToolDefinition def;
        def.name.assign(alias);
        def.description.assign(desc);
        auto presentation = item->find("provider_schema");
        if (presentation != item->end() && (!provider_visible || !presentation->is_object()))
            return std::string("invalid provider schema");
        wire_json::replace(&def.input_schema, presentation == item->end() ? schema : *presentation);
        ir::Json sig_doc = {
            {"name", alias}, {"description", desc}, {"input_schema", def.input_schema}};
        auto signature = sig_doc.dump();
        if (provider_visible) {
            manifest.provider_tools.push_back(transfer::move(def));
            manifest.surface.rows.push_back({alias, signature, alias});
        } else {
            manifest.surface.rows.push_back({alias, signature, ""});
        }
        manifest.dispatch.bindings.push_back(
            {canonical, std::string(execution::singleton), binding_token++});
        manifest.dispatch.aliases.push_back(
            {alias, canonical, mode, provider_visible, alias_token++});
        ir::Json search_doc = {{"alias", alias},        {"domain", domain},   {"summary", summary},
                               {"mode", mode_str},      {"namespace", space}, {"family", family},
                               {"module_id", module_id}};
        if (auto details = item->find("search_contract"); details != item->end()) {
            if (!details->is_object())
                return std::string("invalid discovery contract");
            for (auto [key, value] : details->items()) {
                if (key == "execution" || key == "input_contract") {
                    if (!value.is_object())
                        return std::string("invalid discovery schema");
                } else if (key == "tags") {
                    if (!value.is_array() || !string_array(&value))
                        return std::string("invalid discovery tags");
                } else if ((key != "use_when" && key != "do_not_use_when") || !value.is_string())
                    return std::string("invalid discovery guidance");
            }
            wire_json::replace(&search_doc, *details);
            if (search_doc.contains("execution")) {
                search_doc["execution"].erase("is_parallel_safe");
                search_doc["execution"].erase("lifecycle_access");
            }
            wire_json::put(&search_doc, "alias", alias);
            wire_json::put(&search_doc, "domain", domain);
            wire_json::put(&search_doc, "purpose", summary);
            wire_json::put(&search_doc, "invocation_mode", mode_str);
            wire_json::put(&search_doc, "namespace", space);
            wire_json::put(&search_doc, "family", family);
            wire_json::put(&search_doc, "module_id", module_id);
        }
        ir::Json contract_doc = {{"alias", alias},
                                 {"canonical", canonical},
                                 {"description", desc},
                                 {"input_schema", schema}};
        if (auto output = item->find("output_schema"); output != item->end()) {
            if (!output->is_object())
                return std::string("invalid tool output schema");
            wire_json::put(&contract_doc, "output_schema", *output);
        }
        manifest.catalog.rows.push_back(
            {alias, tool_lower_ascii(alias), domain, transfer::move(space), transfer::move(family),
             transfer::move(module_id), transfer::move(tags), search_doc.dump(),
             provider_visible ? signature : std::string{}, contract_doc.dump()});
    }
    if (auto aliases = doc.find("domain_aliases"); aliases != doc.end()) {
        if (!aliases->is_object())
            return std::string("invalid discovery domain aliases");
        for (auto [key, owner] : aliases->items()) {
            if (key.empty() || !owner.is_string() || owner.empty())
                return std::string("invalid discovery domain alias");
            manifest.catalog.domain_aliases.emplace(key, owner.get<std::string>());
        }
    }
    if (doc.contains("search_rank")) {
        auto rank = parse_search_rank(&doc["search_rank"]);
        if (std::holds_alternative<std::string>(rank))
            return std::get<std::string>(transfer::move(rank));
        auto parsed = std::get<execution::search::Manifest>(transfer::move(rank));
        if (parsed.generation != manifest.generation)
            return std::string("search rank generation does not match the facet generation");
        manifest.search_rank.emplace(transfer::move(parsed));
    }
    return DeclaredTools{transfer::move(manifest), transfer::move(rules)};
}
}
