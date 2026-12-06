#pragma once
#include "pal_native/model_types.hpp"

namespace pal::native_v1::model::recovery {
inline constexpr std::string_view continuation_instruction =
    "Output limit reached. Continue directly from the exact point where the prior response stopped. "
    "Do not recap or apologize. Emit complete tool calls only.";

struct Candidate {
    ir::RequestRef request;
    ir::MessageBatch appended; // only new semantic material, separately priced
};

// Provider-neutral request construction. L, tools and the established
// active projection stay as immutable pins. The newly authored suffix is
// the only newly sealed message batch.
inline ir::Result<Candidate> compile_candidate(ir::RequestRef source, ir::ResponseRef truncated,
                                               bool continuation, std::uint64_t upper,
                                               std::uint64_t attempt) {
    if (!source || !source->messages || !upper || upper > 65535 ||
        (continuation &&
         (!truncated || truncated->finish_reason != ir::Finish::length || !attempt)))
        return ir::Error{ir::ErrorKind::schema, "invalid native recovery candidate"};
    if (continuation &&
        (truncated->message.state != ir::State::complete ||
         std::any_of(truncated->message.parts.begin(), truncated->message.parts.end(),
                     [](auto const& part) { return std::holds_alternative<ir::ToolCall>(part); })))
        return ir::Error{ir::ErrorKind::schema,
                         "recovery continuation requires sanitized assistant"};
    auto next = *source;
    next.policy.max_output_tokens = upper;
    if (!continuation) {
        auto sealed = ir::NativeValues::seal_request(std::move(next));
        if (auto* error = std::get_if<ir::Error>(&sealed))
            return *error;
        return Candidate{std::move(std::get<ir::RequestRef>(sealed)), {}};
    }

    // A fixed synthetic instruction ID derives from the exact previous
    // attempt. This is an internal semantic message, never a durable turn.
    ir::Message instruction;
    instruction.role = ir::Role::user;
    instruction.state = ir::State::complete;
    instruction.message_id = truncated->message.message_id + "-recovery-" + std::to_string(attempt);
    instruction.semantic_kind = "output_continuation";
    instruction.parts.emplace_back(ir::Text{std::string(continuation_instruction)});
    auto appended = ir::NativeValues::seal_messages({truncated->message, std::move(instruction)});
    if (auto* error = std::get_if<ir::Error>(&appended))
        return *error;
    auto batch = std::move(std::get<ir::MessageBatch>(appended));
    if (!source->messages->empty()) {
        auto full = ir::MessageSlice::select(source->messages, 0, source->messages->size());
        if (auto* error = std::get_if<ir::Error>(&full))
            return *error;
        auto tail =
            ir::NativeValues::seal_active_input({std::move(std::get<ir::MessageSlice>(full))});
        if (auto* error = std::get_if<ir::Error>(&tail))
            return *error;
        auto active = std::move(std::get<ir::ActiveInput>(tail));
        if (source->active_input) {
            auto combined =
                ir::NativeValues::join_active_input(source->active_input, std::move(active));
            if (auto* error = std::get_if<ir::Error>(&combined))
                return *error;
            next.active_input = std::move(std::get<ir::ActiveInput>(combined));
        } else
            next.active_input = std::move(active);
    }
    next.messages = batch;
    next.metadata.erase("prompt_budget_snapshot");
    auto sealed = ir::NativeValues::seal_request(std::move(next));
    if (auto* error = std::get_if<ir::Error>(&sealed))
        return *error;
    return Candidate{std::move(std::get<ir::RequestRef>(sealed)), std::move(batch)};
}
}
