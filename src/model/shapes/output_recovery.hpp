#pragma once
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "model_failure.hpp"
#include "replay_repair.hpp"
#include "../recovery_policy.hpp"
#include <array>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace pal::native_v1::model::shapes::recovery {
inline Failure invalid(std::string diagnostic) {
    return failure(FailureKind::protocol, Extent::not_submitted, transfer::move(diagnostic));
}
template <class Converter> ReplayRepairResult repair_revoked(ir::Replay replay) {
    constexpr std::string_view shape = Converter::shape;
    if constexpr (shape == "openai_completion")
        return repair::completion(transfer::move(replay), {});
    else if constexpr (shape == "openai_response")
        return repair::sequence(transfer::move(replay), {}, "output", "function_call", "call_id",
                                true);
    else if constexpr (shape == "anthropic_messages")
        return repair::sequence(transfer::move(replay), {}, "content", "tool_use", "id", false);
    else if constexpr (shape == "gemini_interactions")
        return repair::sequence(transfer::move(replay), {}, "steps", "function_call", "id", false);
    else
        return {};
}
template <class Converter> std::optional<ir::Replay> joined_replay(std::vector<ir::Replay> values) {
    if (values.empty())
        return {};
    auto result = std::exchange(values.front(), {});
    if (values.size() == 1)
        return result;
    constexpr std::string_view shape = Converter::shape;
    ir::Json merged = ir::Json::array(), sources = ir::Json::array();
    auto append = [shape, out = &result, sources = &sources, merged = &merged](ir::Replay value) {
        if (value.shape.value != out->shape.value || value.endpoint_id != out->endpoint_id ||
            value.model_id != out->model_id || !value.payload.is_object())
            return false;
        sources->push_back(value.source_payload ? std::exchange(*value.source_payload, {})
                                                : value.payload);
        if constexpr (shape == "openai_completion") {
            auto messages = value.payload.find("messages");
            if (messages != value.payload.end()) {
                if (!messages->is_array())
                    return false;
                for (auto message = (*messages).begin(); message != (*messages).end(); ++message)
                    if (!message->is_null()) {
                        if (!message->is_object())
                            return false;
                        merged->push_back(std::exchange(*message, {}));
                    }
            } else if (auto message = value.payload.find("message");
                       message != value.payload.end() && !message->is_null()) {
                if (!message->is_object())
                    return false;
                merged->push_back(std::exchange(*message, {}));
            }
        } else {
            constexpr std::string_view key = shape == "openai_response"      ? "output"
                                             : shape == "anthropic_messages" ? "content"
                                                                             : "steps";
            if (auto items = value.payload.find(key); items != value.payload.end()) {
                if (!items->is_array())
                    return false;
                for (auto item = (*items).begin(); item != (*items).end(); ++item) {
                    if (!item->is_object())
                        return false;
                    merged->push_back(std::exchange(*item, {}));
                }
            }
        }
        return true;
    };
    // Preserve the first binding and raw source before moving its payload.
    if (!append(result))
        return {};
    for (std::size_t index = 1; index < values.size(); ++index)
        if (!append(std::exchange(values[index], {})))
            return {};
    constexpr std::string_view key = shape == "openai_completion"    ? "messages"
                                     : shape == "openai_response"    ? "output"
                                     : shape == "anthropic_messages" ? "content"
                                                                     : "steps";
    wire_json::replace(&result.payload, ir::Json{{std::string(key), transfer::move(merged)}});
    result.source_payload.emplace(ir::Json{{"attempts", transfer::move(sources)}});
    return result;
}

struct UsageFold {
    ir::Usage result;
    std::array<bool, 6> presence{true, true, true, true, true, true};
    std::set<std::string> anomalies;
    bool add(ir::Usage const* value) {
        // The same field ordering as the public usage contract. Missing is
        // never treated as a reported zero; arithmetic overflow is a refusal.
        constexpr std::array<std::string_view, 6> names{
            "input_tokens",     "output_tokens", "cached_input_tokens", "cache_write_input_tokens",
            "reasoning_tokens", "cost"};
        std::array<std::int64_t, 5> fields{
            value->input_tokens, value->output_tokens, value->cached_input_tokens,
            value->cache_write_input_tokens, value->reasoning_tokens};
        std::array<std::int64_t*, 5> accumulators{
            &result.input_tokens, &result.output_tokens, &result.cached_input_tokens,
            &result.cache_write_input_tokens, &result.reasoning_tokens};
        auto has = [value, names](std::size_t index, bool nonzero) {
            return std::find(value->reported_fields.begin(), value->reported_fields.end(),
                             names[index]) != value->reported_fields.end() ||
                   (value->reported && value->input_accounting == "unknown" &&
                    value->reported_fields.empty() && nonzero);
        };
        for (std::size_t index = 0; index < fields.size(); ++index) {
            if (fields[index] < 0 ||
                fields[index] > std::numeric_limits<std::int64_t>::max() - *accumulators[index])
                return false;
            *accumulators[index] += fields[index];
            presence[index] = presence[index] && has(index, fields[index] != 0);
        }
        if (value->uncached_input_tokens < 0 ||
            value->uncached_input_tokens >
                std::numeric_limits<std::int64_t>::max() - result.uncached_input_tokens ||
            value->cost < 0 || !std::isfinite(value->cost + result.cost))
            return false;
        result.uncached_input_tokens += value->uncached_input_tokens;
        result.cost += value->cost;
        presence[5] = presence[5] && has(5, value->cost != 0);
        result.reported = result.reported || value->reported;
        result.final = result.final && value->final;
        result.reasoning_tokens_reported =
            result.reasoning_tokens_reported && value->reasoning_tokens_reported;
        if (!value->usage_anomaly.empty())
            anomalies.insert(value->usage_anomaly);
        return true;
    }
    UsageFold() {
        result.input_accounting.assign("aggregate");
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
        for (auto anomaly = anomalies.cbegin(); anomaly != anomalies.cend(); ++anomaly) {
            if (!result.usage_anomaly.empty())
                result.usage_anomaly += ',';
            result.usage_anomaly += *anomaly;
        }
        return std::exchange(result, {});
    }
};

template <class Converter>
RecoveryResult transform(RecoveryTransform command, std::string endpoint, std::string model) {
    auto valid = [endpoint = std::string_view(endpoint),
                  model = std::string_view(model)](std::span<RecoveryFragment const> fragments) {
        for (auto item = fragments.begin(); item != fragments.end(); ++item) {
            if (!item->response || item->response->message.role != ir::Role::assistant ||
                item->response->message.message_id.empty())
                return false;
            auto const* replay = &item->response->message.replay;
            if (*replay && ((*replay)->shape.value != Converter::shape ||
                            (*replay)->endpoint_id != endpoint || (*replay)->model_id != model))
                return false;
        }
        return true;
    };
    if (command.retained.empty() || !valid(command.retained) || !valid(command.discarded))
        return invalid("recovery fragment binding mismatch");
    auto seal = [](ir::Response response) -> RecoveryResult {
        auto result = ir::NativeValues::seal_response(transfer::move(response));
        if (auto* error = std::get_if<ir::Error>(&result)) {
            auto refusal = invalid(std::string(error->diagnostic));
            refusal.ir_error.emplace(error->kind);
            return refusal;
        }
        return Completed{std::get<ir::ResponseRef>(transfer::move(result)), ReplayProof::exact};
    };
    if (command.operation == RecoveryOperation::sanitize) {
        if (command.retained.size() != 1 || !command.discarded.empty())
            return invalid("invalid truncated response transform");
        auto fragment = std::exchange(command.retained.front(), {});
        if (fragment.response->finish_reason != ir::Finish::length)
            return invalid("truncation requires a length response");
        auto message = fragment.response->message;
        auto sanitize = [](ir::Message* message) {
            if (!recovery_policy::committed_tools(
                    lease::access::make_ro(std::as_const(*message)))) {
                auto removed = std::ranges::remove(message->parts, ir::Part{ir::ToolCall{}}.index(),
                                                   &ir::Part::index);
                bool revoked = !removed.empty();
                message->parts.erase(removed.begin(), removed.end());
                if (revoked && message->controls.recovery_replay != ir::RecoveryReplay::preserve &&
                    message->replay) {
                    auto repaired =
                        repair_revoked<Converter>(*std::exchange(message->replay, std::nullopt));
                    if (repaired.code != ReplayRepairCode::ok || !repaired.replay)
                        return false;
                    message->replay.emplace(*transfer::move(repaired).replay);
                }
            }
            message->state = ir::State::complete;
            return true;
        };
        if (!sanitize(&message))
            return invalid("truncated replay repair refused");
        auto retained = std::exchange(fragment.response, {});
        return seal({transfer::move(message), retained->finish_reason, retained->usage,
                     retained->provider_response_count, retained->provider_generation_id,
                     retained->returned_model, retained->actual_provider, retained->service_tier,
                     transfer::move(fragment).attempt_ids, retained->reasoning_context});
    }
    if (command.operation != RecoveryOperation::merge)
        return invalid("unknown recovery operation");
    const auto last = command.retained.back().response;
    // Assemble the retained semantic body once; discarded attempts still count
    // in the independent usage and provider receipt fold.
    std::vector<ir::Part> parts;
    std::vector<std::string> attempts;
    std::uint64_t count = 0;
    std::vector<ir::Replay> replays;
    bool missing = false;
    for (std::size_t index = 0; index < command.retained.size(); ++index) {
        auto response = command.retained[index].response;
        for (std::size_t part = 0; part < response->message.parts.size(); ++part)
            if (index + 1 == command.retained.size() ||
                !std::holds_alternative<ir::ToolCall>(response->message.parts[part]))
                parts.push_back(response->message.parts[part]);
        if (response->message.replay)
            replays.push_back(*response->message.replay);
        else if (!response->message.parts.empty() || response->finish_reason != ir::Finish::length)
            missing = true;
    }
    if (missing && !replays.empty())
        return invalid("recovery cannot discard partially available provider replay");
    bool has_replay = !replays.empty();
    auto replay = joined_replay<Converter>(transfer::move(replays));
    if (has_replay && !replay)
        return invalid("recovery replay merge refused");
    UsageFold usage;
    std::set<std::string> seen;
    for (auto* fragments : {&command.discarded, &command.retained})
        for (auto fragment = (*fragments).begin(); fragment != (*fragments).end(); ++fragment) {
            if (!usage.add(&fragment->response->usage) ||
                fragment->response->provider_response_count >
                    std::numeric_limits<std::uint64_t>::max() - count)
                return invalid("recovery usage overflow");
            count += fragment->response->provider_response_count;
            for (auto id = fragment->attempt_ids.begin(); id != fragment->attempt_ids.end(); ++id)
                if (seen.insert(*id).second)
                    attempts.push_back(std::exchange(*id, {}));
        }
    auto const* original = &last->message;
    ir::Message message{original->role,
                        transfer::move(parts),
                        command.retained.front().response->message.message_id,
                        original->state,
                        original->semantic_kind,
                        original->prompt_region,
                        transfer::move(replay),
                        original->metadata,
                        original->instruction_scope,
                        original->owner,
                        original->controls};
    return seal({transfer::move(message), last->finish_reason, usage.finish(), count,
                 last->provider_generation_id, last->returned_model, last->actual_provider,
                 last->service_tier, transfer::move(attempts), last->reasoning_context});
}
}
