#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "observation_tool.hpp"
#include "package_completion.hpp"
#include "../config/package_inventory.hpp"

namespace pal::native_v1::bootstrap::package_observation {
struct Query {
    config::packages::Jobs jobs;
    unsigned wait{};
};
using Inspect = std::function<void(Query, std::function<void(config::packages::Outcome)>)>;
inline std::variant<Query, ObservationRejected> parse(ir::Json arguments) {
    namespace pkg = config::packages;
    if (!arguments.is_object())
        return ObservationRejected{"invalid_arguments", "Expected package status arguments."};
    for (auto [key, value] : arguments.items())
        if (key != "job_id" && key != "wait_ms")
            return ObservationRejected{"invalid_arguments",
                                       "unexpected argument; accepted fields: job_id, wait_ms"};
    pkg::Jobs jobs;
    if (auto id = arguments.find("job_id"); id != arguments.end() && !id->is_null()) {
        if (!id->is_string() || !pkg::job_id(*id->get_ptr<std::string const*>()))
            return ObservationRejected{
                "invalid_arguments",
                "job_id must be a 32-character lowercase hexadecimal ID from a package job receipt, or null"};
        jobs.id.emplace(id->get<std::string>());
    }
    if (auto wait = arguments.find("wait_ms"); wait != arguments.end()) {
        if (!wait->is_number_integer() || *wait < 0 || *wait > 5000)
            return ObservationRejected{"invalid_arguments",
                                       "wait_ms must be an integer between 0 and 5000"};
        if (*wait != 0 && !jobs.id)
            return ObservationRejected{"invalid_arguments", "wait_ms requires job_id"};
    }
    return Query{transfer::move(jobs),
                 arguments.contains("wait_ms") ? arguments["wait_ms"].get<unsigned>() : 0u};
}
using Published = std::function<void(package_completion::Stamp, std::string)>;
inline NativeToolSpec declaration(Inspect inspect, Published published) {
    std::string alias = "inspect_package_status";
    auto description =
        "Inspect package installation stages, failures, private environments and activation results.";
    ir::Json schema{
        {"type", "object"},
        {"additionalProperties", false},
        {"properties",
         {{"job_id",
           {{"anyOf", ir::Json::array({{{"type", "string"}}, {{"type", "null"}}})},
            {"default", nullptr},
            {"description",
             "Exact job_id returned by install_package, prepare_package, or uninstall_plugin, or listed by inspect_package_status. Omit for recent jobs and package records."}}},
          {"wait_ms",
           {{"type", "integer"},
            {"minimum", 0},
            {"maximum", 5000},
            {"default", 0},
            {"description",
             "Optional bounded wait for this job before returning status; requires job_id. Use when no completion notification is available, not for repeated short polling."}}}}}};
    auto prepare =
        NativeToolStart{[inspect = transfer::move(inspect), published = transfer::move(published)](
                            ToolCallRequest req, NativeToolDone done) {
            auto parsed = parse(std::exchange(req.arguments, {}));
            auto id = std::holds_alternative<Query>(parsed) ? std::get<Query>(parsed).jobs.id
                                                            : std::nullopt;
            auto reply = [req = transfer::move(req), done = transfer::move(done), published,
                          id = transfer::move(id)](ObservationPayload payload) {
                std::optional<package_completion::Stamp> stamp;
                if (auto* document = std::get_if<ir::Json>(&payload); published && id && document)
                    if (auto found = package_completion::status_stamp(*id, document))
                        stamp.emplace(*transfer::move(found));
                if (!dialogue_timestamp())
                    return done(Fault{FaultKind::unavailable, Extent::not_applied,
                                      "observation timestamp unavailable"});
                auto result = inspection_receipt("plugins", req.call_id, req.tool_name,
                                                 transfer::move(payload));
                if (auto* value = std::get_if<ToolCallResult>(&result); stamp && value)
                    lease::access::make_rw(value->full_publication)
                        .assign(std::function<void(std::string)>{
                            [published, token = transfer::move(stamp).value()](std::string scope) {
                                published(token, transfer::move(scope));
                            }});
                done(transfer::move(result));
            };
            if (std::holds_alternative<ObservationRejected>(parsed))
                return reply(std::get<ObservationRejected>(transfer::move(parsed)));
            auto query = std::get<Query>(transfer::move(parsed));
            inspect(transfer::move(query),
                    [reply = transfer::move(reply)](config::packages::Outcome result) {
                        if (auto* failure = std::get_if<config::packages::Failure>(&result))
                            return reply(ObservationFailure{"package_operation_failed",
                                                            std::exchange(failure->diagnostic, {}),
                                                            failure->system});
                        reply(std::get<ir::Json>(transfer::move(result)));
                    });
        }};
    NativeToolSpec tool{ToolSchedule::owner_managed,
                        {alias, description, transfer::move(schema)},
                        "intro_plugin_package_status",
                        "plugin",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank = execution::search::Record{
        .alias = alias,
        .lower_alias = alias,
        .domain = tool.domain,
        .alias_words = {"inspect", "package", "status"},
        .alias_action = {"inspect"},
        .objects = {"status"},
        .vocabulary = {"status", "state", "show", "get", "installation"},
        .purpose = {"inspect", "package", "installation", "stages", "failures", "private",
                    "environments", "activation", "results"},
        .primary = {"inspect"}};
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    tool.discovery.emplace(NativeDiscovery{
        "plugins",
        "introspection",
        "package",
        transfer::move(rank),
        {{"tags", ir::Json::array()},
         {"execution",
          {{"effect_kind", "local_read"},
           {"idempotency", "idempotent"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          "Inspecting progress or diagnosing dependencies; use job_id and bounded wait_ms when no completion notification is available."},
         {"do_not_use_when",
          "Repeated polling when a completion notice is scheduled. Reading a plugin's application data."}}});
    return tool;
}
}
