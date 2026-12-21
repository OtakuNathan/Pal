#pragma once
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
    for (auto const& [key, value] : arguments.items())
        if (key != "job_id" && key != "wait_ms")
            return ObservationRejected{"invalid_arguments",
                                       "unexpected argument; accepted fields: job_id, wait_ms"};
    pkg::Jobs jobs;
    if (auto id = arguments.find("job_id"); id != arguments.end() && !id->is_null()) {
        if (!id->is_string() || !pkg::job_id(id->get_ref<std::string const&>()))
            return ObservationRejected{
                "invalid_arguments",
                "job_id must be a 32-character lowercase hexadecimal ID from a package job receipt, or null"};
        jobs.id = id->get<std::string>();
    }
    if (auto wait = arguments.find("wait_ms"); wait != arguments.end()) {
        if (!wait->is_number_integer() || *wait < 0 || *wait > 5000)
            return ObservationRejected{"invalid_arguments",
                                       "wait_ms must be an integer between 0 and 5000"};
        if (*wait != 0 && !jobs.id)
            return ObservationRejected{"invalid_arguments", "wait_ms requires job_id"};
    }
    return Query{std::move(jobs),
                 arguments.contains("wait_ms") ? arguments["wait_ms"].get<unsigned>() : 0u};
}
using Published = std::function<void(package_completion::Stamp, std::string)>;
inline NativeToolSpec declaration(Inspect inspect, Published published) {
    NativeToolSpec tool;
    tool.definition.name = "inspect_package_status";
    tool.canonical = "intro_plugin_package_status";
    tool.domain = "plugin";
    tool.mode = execution::Mode::indirect;
    tool.definition.description = tool.summary =
        "Inspect package installation stages, failures, private environments and activation results.";
    tool.definition.input_schema = {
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
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"inspect", "package", "status"};
    rank.alias_action = rank.primary = {"inspect"};
    rank.objects = {"status"};
    rank.vocabulary = {"status", "state", "show", "get", "installation"};
    rank.purpose = {"inspect", "package",      "installation", "stages", "failures",
                    "private", "environments", "activation",   "results"};
    rank.domain_base = rank.purpose;
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    tool.discovery = NativeDiscovery{
        "plugins",
        "introspection",
        "package",
        std::move(rank),
        {{"tags", ir::Json::array()},
         {"execution",
          {{"effect_kind", "local_read"},
           {"idempotency", "idempotent"},
           {"lifecycle_access", "owner_managed"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          "Inspecting progress or diagnosing dependencies; use job_id and bounded wait_ms when no completion notification is available."},
         {"do_not_use_when",
          "Repeated polling when a completion notice is scheduled. Reading a plugin's application data."}}};
    tool.handler = NativeToolStart{[inspect = std::move(inspect), published = std::move(published)](
                                       ToolCallRequest req, NativeToolDone done) {
        auto parsed = parse(std::move(req.arguments));
        auto* query = std::get_if<Query>(&parsed);
        auto reply = [req = std::move(req), done = std::move(done), published,
                      id = query ? query->jobs.id : std::nullopt](ObservationPayload payload) {
            std::optional<package_completion::Stamp> stamp;
            if (auto* document = std::get_if<ir::Json>(&payload); published && id && document)
                stamp = package_completion::status_stamp(*id, *document);
            auto run = inspection_handler(
                "plugins", [payload = std::move(payload)](ir::Json, std::string) mutable {
                    return std::move(payload);
                });
            auto result = run(req);
            if (auto* value = std::get_if<ToolCallResult>(&result); stamp && value)
                value->full_publication = [published,
                                           token = std::move(*stamp)](std::string scope) {
                    published(token, std::move(scope));
                };
            done(std::move(result));
        };
        if (auto* rejected = std::get_if<ObservationRejected>(&parsed))
            return reply(std::move(*rejected));
        inspect(std::get<Query>(std::move(parsed)), [reply = std::move(reply)](
                                                        config::packages::Outcome result) {
            if (auto* failure = std::get_if<config::packages::Failure>(&result))
                return reply(ObservationFailure{"package_operation_failed",
                                                std::move(failure->diagnostic), failure->system});
            reply(std::get<ir::Json>(std::move(result)));
        });
    }};
    return tool;
}
}
