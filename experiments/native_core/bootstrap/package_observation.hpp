#pragma once
#include "observation_tool.hpp"
#include "../config/package_inventory.hpp"

namespace pal::native_v1::bootstrap::package_observation {
inline ObservationPayload status(std::string root, ir::Json arguments) {
  namespace pkg = config::packages;
  if(!arguments.is_object()) return ObservationRejected{"invalid_arguments", "Expected package status arguments."};
  for(auto const& [key, value] : arguments.items())
    if(key != "job_id" && key != "wait_ms") return ObservationRejected{"invalid_arguments", "Unexpected package status argument."};
  pkg::Jobs jobs;
  if(auto id = arguments.find("job_id"); id != arguments.end() && !id->is_null()) {
    if(!id->is_string() || !pkg::job_id(id->get_ref<std::string const&>())) return ObservationRejected{"invalid_arguments", "Invalid job id"};
    jobs.id = id->get<std::string>();
  }
  if(auto wait = arguments.find("wait_ms"); wait != arguments.end()) {
    if(!wait->is_number_integer() || *wait < 0 || *wait > 5000)
      return ObservationRejected{"invalid_arguments", "wait_ms must be an integer between 0 and 5000"};
    if(*wait != 0 && !jobs.id) return ObservationRejected{"invalid_arguments", "wait_ms requires job_id"};
  }
  // No job can survive the runtime lease handover as an active task.
  // Only the process that owns an in-flight job can wait on its completion.
  auto value = pkg::inspect(std::move(root), std::move(jobs));
  if(auto* failure = std::get_if<pkg::Failure>(&value)) return ObservationFailure{"package_operation_failed", std::move(failure->diagnostic), failure->system};
  return std::get<ir::Json>(std::move(value));
}
inline NativeToolSpec declaration(std::string root) {
  NativeToolSpec tool;
  tool.definition.name = "inspect_package_status";
  tool.canonical = "intro_plugin_package_status";
  tool.domain = "plugin";
  tool.mode = execution::Mode::indirect;
  tool.definition.description = tool.summary = "Inspect package installation stages, failures, private environments and activation results.";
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
  rank.purpose = {"inspect", "package", "installation", "stages", "failures", "private", "environments", "activation", "results"};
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
       {"use_when", "Inspecting progress or diagnosing dependencies; use job_id and bounded wait_ms when no completion notification is available."},
       {"do_not_use_when", "Repeated polling when a completion notice is scheduled. Reading a plugin's application data."}}};
  tool.handler = NativeToolPreparation{[root = std::move(root)](ToolCallRequest request) -> NativeToolWork {
    return [root, request = std::move(request)] {
      auto run = inspection_handler("plugins", [root](ir::Json args, std::string) { return status(root, std::move(args)); });
      return run(request);
    };
  }};
  return tool;
}
}
