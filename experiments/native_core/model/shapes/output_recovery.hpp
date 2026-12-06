#pragma once
#include "model_failure.hpp"
#include "replay_repair.hpp"
#include "../recovery_policy.hpp"
#include <array>
#include <cmath>
#include <limits>
#include <set>

namespace pal::native_v1::model::shapes::recovery {
inline Failure invalid(std::string diagnostic) {
    return failure(FailureKind::protocol, Extent::not_submitted, std::move(diagnostic));
}
template <class Converter> ReplayRepairResult repair_revoked(ir::Replay replay) {
    constexpr std::string_view shape = Converter::shape;
    if constexpr (shape == "openai_completion")
        return repair::completion(std::move(replay), {});
    else if constexpr (shape == "openai_response")
        return repair::sequence(std::move(replay), {}, "output", "function_call", "call_id", true);
    else if constexpr (shape == "anthropic_messages")
        return repair::sequence(std::move(replay), {}, "content", "tool_use", "id");
    else if constexpr (shape == "gemini_interactions")
        return repair::sequence(std::move(replay), {}, "steps", "function_call", "id");
    else
        return {};
}
template <class Converter> std::optional<ir::Replay> joined_replay(std::vector<ir::Replay> values) {
    if (values.empty())
        return {};
    auto result = std::move(values.front());
    if (values.size() == 1)
        return result;
    constexpr std::string_view shape = Converter::shape;
    ir::Json merged = ir::Json::array(), sources = ir::Json::array();
    auto append = [&](ir::Replay value) {
        if (value.shape.value != result.shape.value || value.endpoint_id != result.endpoint_id ||
            value.model_id != result.model_id || !value.payload.is_object())
            return false;
        sources.push_back(value.source_payload ? std::move(*value.source_payload) : value.payload);
        if constexpr (shape == "openai_completion") {
            auto messages = value.payload.find("messages");
            if (messages != value.payload.end()) {
                if (!messages->is_array())
                    return false;
                for (auto& message : *messages)
                    if (!message.is_null()) {
                        if (!message.is_object())
                            return false;
                        merged.push_back(std::move(message));
                    }
            } else if (auto message = value.payload.find("message");
                       message != value.payload.end() && !message->is_null()) {
                if (!message->is_object())
                    return false;
                merged.push_back(std::move(*message));
            }
        } else {
            constexpr std::string_view key = shape == "openai_response"      ? "output"
                                             : shape == "anthropic_messages" ? "content"
                                                                             : "steps";
            if (auto items = value.payload.find(key); items != value.payload.end()) {
                if (!items->is_array())
                    return false;
                for (auto& item : *items) {
                    if (!item.is_object())
                        return false;
                    merged.push_back(std::move(item));
                }
            }
        }
        return true;
    };
    // Preserve the first binding and raw source before moving its payload.
    if (!append(result))
        return {};
    for (std::size_t index = 1; index < values.size(); ++index)
        if (!append(std::move(values[index])))
            return {};
    constexpr std::string_view key = shape == "openai_completion"    ? "messages"
                                     : shape == "openai_response"    ? "output"
                                     : shape == "anthropic_messages" ? "content"
                                                                     : "steps";
    result.payload = ir::Json{{std::string(key), std::move(merged)}};
    result.source_payload = ir::Json{{"attempts", std::move(sources)}};
    return result;
}

struct UsageFold {
    ir::Usage result;
    std::array<bool, 6> presence{true, true, true, true, true, true};
    std::set<std::string> anomalies;
    bool add(ir::Usage const& value) {
        // The same field ordering as the public usage contract. Missing is
        // never treated as a reported zero; arithmetic overflow is a refusal.
        constexpr std::array<std::string_view, 6> names{
            "input_tokens",     "output_tokens", "cached_input_tokens", "cache_write_input_tokens",
            "reasoning_tokens", "cost"};
        std::array<std::int64_t, 5> fields{value.input_tokens, value.output_tokens,
                                           value.cached_input_tokens,
                                           value.cache_write_input_tokens, value.reasoning_tokens};
        std::array<std::int64_t*, 5> accumulators{
            &result.input_tokens, &result.output_tokens, &result.cached_input_tokens,
            &result.cache_write_input_tokens, &result.reasoning_tokens};
        auto has = [&](std::size_t index, bool nonzero) {
            return std::find(value.reported_fields.begin(), value.reported_fields.end(),
                             names[index]) != value.reported_fields.end() ||
                   (value.reported && value.input_accounting == "unknown" &&
                    value.reported_fields.empty() && nonzero);
        };
        for (std::size_t index = 0; index < fields.size(); ++index) {
            if (fields[index] < 0 ||
                fields[index] > std::numeric_limits<std::int64_t>::max() - *accumulators[index])
                return false;
            *accumulators[index] += fields[index];
            presence[index] = presence[index] && has(index, fields[index] != 0);
        }
        if (value.uncached_input_tokens < 0 ||
            value.uncached_input_tokens >
                std::numeric_limits<std::int64_t>::max() - result.uncached_input_tokens ||
            value.cost < 0 || !std::isfinite(value.cost + result.cost))
            return false;
        result.uncached_input_tokens += value.uncached_input_tokens;
        result.cost += value.cost;
        presence[5] = presence[5] && has(5, value.cost != 0);
        result.reported = result.reported || value.reported;
        result.final = result.final && value.final;
        result.reasoning_tokens_reported =
            result.reasoning_tokens_reported && value.reasoning_tokens_reported;
        if (!value.usage_anomaly.empty())
            anomalies.insert(value.usage_anomaly);
        return true;
    }
    UsageFold() {
        result.input_accounting = "aggregate";
        result.final = true;
        result.reasoning_tokens_reported = true;
    }
    ir::Usage finish() {
        constexpr std::array<std::string_view, 6> names{
            "input_tokens",     "output_tokens", "cached_input_tokens", "cache_write_input_tokens",
            "reasoning_tokens", "cost"};
        for (std::size_t index = 0; index < names.size(); ++index)
            if (presence[index])
                result.reported_fields.emplace_back(names[index]);
        for (auto const& anomaly : anomalies) {
            if (!result.usage_anomaly.empty())
                result.usage_anomaly += ',';
            result.usage_anomaly += anomaly;
        }
        return std::move(result);
    }
};

template <class Converter>
RecoveryResult transform(RecoveryTransform command, std::string endpoint, std::string model) {
    auto valid = [&](RecoveryFragment const& fragment) {
        if (!fragment.response || fragment.response->message.role != ir::Role::assistant ||
            fragment.response->message.message_id.empty())
            return false;
        auto const& replay = fragment.response->message.replay;
        return !replay || (replay->shape.value == Converter::shape &&
                           replay->endpoint_id == endpoint && replay->model_id == model);
    };
    if (command.retained.empty() ||
        !std::all_of(command.retained.begin(), command.retained.end(), valid) ||
        !std::all_of(command.discarded.begin(), command.discarded.end(), valid))
        return invalid("recovery fragment binding mismatch");
    auto seal = [](ir::Response response) -> RecoveryResult {
        auto result = ir::NativeValues::seal_response(std::move(response));
        if (auto* error = std::get_if<ir::Error>(&result))
            return ir_protocol_failure(*error, Extent::not_submitted);
        return Completed{std::move(std::get<ir::ResponseRef>(result)), ReplayProof::exact};
    };
    if (command.operation == RecoveryOperation::sanitize) {
        if (command.retained.size() != 1 || !command.discarded.empty())
            return invalid("invalid truncated response transform");
        auto& fragment = command.retained.front();
        if (fragment.response->finish_reason != ir::Finish::length)
            return invalid("truncation requires a length response");
        auto result = *fragment.response;
        auto& message = result.message;
        bool keep =
            recovery_policy::committed_tools(lease::access::make_ro(std::as_const(message)));
        bool calls = std::any_of(message.parts.begin(), message.parts.end(), [](auto const& part) {
            return std::holds_alternative<ir::ToolCall>(part);
        });
        bool preserve =
            repair::truthy(repair::field(message.metadata, "preserve_replay_for_output_recovery"));
        if (!keep) {
            std::erase_if(message.parts, [](auto const& part) {
                return std::holds_alternative<ir::ToolCall>(part);
            });
            if (calls && !preserve && message.replay) {
                auto repaired = repair_revoked<Converter>(std::move(*message.replay));
                if (repaired.code != ReplayRepairCode::ok || !repaired.replay)
                    return invalid("truncated replay repair refused");
                message.replay = std::move(repaired.replay);
            }
        }
        message.state = ir::State::complete;
        result.attempt_ids = std::move(fragment.attempt_ids);
        return seal(std::move(result));
    }
    if (command.operation != RecoveryOperation::merge)
        return invalid("unknown recovery operation");
    auto result = *command.retained.back().response;
    result.message.message_id = command.retained.front().response->message.message_id;
    result.message.parts.clear();
    result.attempt_ids.clear();
    result.provider_response_count = 0;
    std::vector<ir::Replay> replays;
    bool missing = false;
    for (std::size_t index = 0; index < command.retained.size(); ++index) {
        auto response = command.retained[index].response;
        for (auto const& part : response->message.parts)
            if (index + 1 == command.retained.size() || !std::holds_alternative<ir::ToolCall>(part))
                result.message.parts.push_back(part);
        if (response->message.replay)
            replays.push_back(*response->message.replay);
        else if (!response->message.parts.empty() || response->finish_reason != ir::Finish::length)
            missing = true;
    }
    if (missing && !replays.empty())
        return invalid("recovery cannot discard partially available provider replay");
    bool has_replay = !replays.empty();
    result.message.replay = joined_replay<Converter>(std::move(replays));
    if (has_replay && !result.message.replay)
        return invalid("recovery replay merge refused");
    UsageFold usage;
    std::set<std::string> seen;
    for (auto* fragments : {&command.discarded, &command.retained})
        for (auto& fragment : *fragments) {
            if (!usage.add(fragment.response->usage) ||
                fragment.response->provider_response_count >
                    std::numeric_limits<std::uint64_t>::max() - result.provider_response_count)
                return invalid("recovery usage overflow");
            result.provider_response_count += fragment.response->provider_response_count;
            for (auto& id : fragment.attempt_ids)
                if (seen.insert(id).second)
                    result.attempt_ids.push_back(std::move(id));
        }
    result.usage = usage.finish();
    return seal(std::move(result));
}
}
