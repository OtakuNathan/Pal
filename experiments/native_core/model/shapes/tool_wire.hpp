#pragma once
#include "basic_http_backend.hpp"

namespace pal::native_v1::model::shapes {
// Bound model options are validated by the converter before mounting.
// Keep sampling policy separate from the transport and from history encoding.
enum class SamplingPolicy { standard, unsupported, requires_no_reasoning };
inline bool generation_option(std::string_view key, ir::Json const& value,
                              bool reasoning_temperature = false) {
    if (key == "vision" || key == "instructions" || key == "send_temperature" ||
        (reasoning_temperature && key == "temperature_with_reasoning"))
        return value.is_boolean();
    if (key == "sampling_policy")
        return value == "standard" || value == "unsupported" || value == "requires_no_reasoning";
    return false;
}
inline bool model_boolean(EndpointConfig const& config, std::string_view name,
                          bool fallback = false) {
    auto option = config.model_options.find(name);
    return option == config.model_options.end() ? fallback : *option == true;
}
inline SamplingPolicy sampling_policy(EndpointConfig const& config) {
    auto option = config.model_options.find("sampling_policy");
    if (option != config.model_options.end()) {
        if (*option == "unsupported")
            return SamplingPolicy::unsupported;
        if (*option == "requires_no_reasoning")
            return SamplingPolicy::requires_no_reasoning;
        return SamplingPolicy::standard; // explicit, validated override
    }
    if (config.shape.value == "openai_completion" || config.shape.value == "openai_response") {
        std::string_view model = config.model_id;
        if (model.starts_with("openai/"))
            model.remove_prefix(7);
        if (model == "gpt-6.2-astra" || model == "gpt-6.2-sol" || model == "gpt-6-astra" ||
            model == "gpt-6.1-sol")
            return SamplingPolicy::unsupported;
        if (model == "gpt-6.1-terra" || model == "gpt-6-sol" || model == "gpt-6-luna")
            return SamplingPolicy::requires_no_reasoning;
    }
    return SamplingPolicy::standard;
}
inline bool allows_temperature(EndpointConfig const& config, ir::Policy const& policy,
                               bool explicit_with_reasoning = false) {
    if (!policy.temperature || !model_boolean(config, "send_temperature", true))
        return false;
    auto const sampling = sampling_policy(config);
    if (sampling == SamplingPolicy::unsupported ||
        (sampling == SamplingPolicy::requires_no_reasoning &&
         policy.thinking_level != ir::Thinking::off))
        return false;
    bool const thinking = policy.thinking_level && policy.thinking_level != ir::Thinking::off;
    return !explicit_with_reasoning || !thinking ||
           model_boolean(config, "temperature_with_reasoning");
}
inline ShapeResult<std::string_view> thinking_wire(ir::Thinking value) {
    switch (value) {
    case ir::Thinking::off:
        return std::string_view("off");
    case ir::Thinking::minimal:
        return std::string_view("minimal");
    case ir::Thinking::low:
        return std::string_view("low");
    case ir::Thinking::medium:
        return std::string_view("medium");
    case ir::Thinking::high:
        return std::string_view("high");
    case ir::Thinking::xhigh:
        return std::string_view("xhigh");
    case ir::Thinking::max:
        return std::string_view("max");
    }
    return invalid_shape_request("invalid thinking level");
}
// This is only used when the original provider argument string is absent;
// native replay always keeps that original string verbatim.
inline void write_argument(std::string& out, ir::Json const& value) {
    if (value.is_object()) {
        out.push_back('{');
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!first)
                out += ", ";
            first = false;
            out += ir::Json(it.key()).dump();
            out += ": ";
            write_argument(out, *it);
        }
        out.push_back('}');
    } else if (value.is_array()) {
        out.push_back('[');
        bool first = true;
        for (auto const& element : value) {
            if (!first)
                out += ", ";
            first = false;
            write_argument(out, element);
        }
        out.push_back(']');
    } else
        out += value.dump();
}
inline ShapeResult<std::string> argument_string(ir::Json const& value) {
    if (!value.is_object())
        return invalid_shape_request("tool arguments must be an object");
    if (auto error = validate_wire_json(value))
        return request_ir_failure(*error);
    std::string out;
    write_argument(out, value);
    return out;
}
}
