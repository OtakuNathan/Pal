#pragma once
#include "../include/pal_native/transfer.hpp"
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
         std::ranges::find(truncated->message.parts, ir::Part{ir::ToolCall{}}.index(),
                           &ir::Part::index) != truncated->message.parts.end()))
        return ir::Error{ir::ErrorKind::schema,
                         "recovery continuation requires sanitized assistant"};
    if (!continuation) {
        auto next = *source.get();
        next.policy.max_output_tokens = upper;
        auto sealed = ir::NativeValues::seal_request(transfer::move(next));
        if (std::holds_alternative<ir::Error>(sealed))
            return std::get<ir::Error>(transfer::move(sealed));
        return Candidate{std::get<ir::RequestRef>(transfer::move(sealed)), {}};
    }

    // A fixed synthetic instruction ID derives from the exact previous
    // attempt. This is an internal semantic message, never a durable turn.
    ir::Message instruction;
    instruction.role = ir::Role::user;
    instruction.state = ir::State::complete;
    instruction.message_id.assign(truncated->message.message_id + "-recovery-" +
                                  std::to_string(attempt));
    instruction.semantic_kind.assign("output_continuation");
    instruction.parts.emplace_back(ir::Text{std::string(continuation_instruction)});
    auto appended =
        ir::NativeValues::seal_messages({truncated->message, transfer::move(instruction)});
    if (std::holds_alternative<ir::Error>(appended))
        return std::get<ir::Error>(transfer::move(appended));
    auto batch = std::get<ir::MessageBatch>(transfer::move(appended));
    auto promoted = [source]() -> ir::Result<ir::ActiveInput> {
        if (source->messages->empty())
            return source->active_input;
        auto full = ir::MessageSlice::select(source->messages, 0, source->messages->size());
        if (std::holds_alternative<ir::Error>(full))
            return std::get<ir::Error>(transfer::move(full));
        auto tail =
            ir::NativeValues::seal_active_input({std::get<ir::MessageSlice>(transfer::move(full))});
        if (std::holds_alternative<ir::Error>(tail))
            return std::get<ir::Error>(transfer::move(tail));
        auto active = std::get<ir::ActiveInput>(transfer::move(tail));
        if (source->active_input)
            return ir::NativeValues::join_active_input(source->active_input,
                                                       transfer::move(active));
        return active;
    }();
    if (std::holds_alternative<ir::Error>(promoted))
        return std::get<ir::Error>(transfer::move(promoted));
    auto next = source->projected(batch, source->left, source->frozen_input,
                                  std::get<ir::ActiveInput>(transfer::move(promoted)));
    next.policy.max_output_tokens = upper;
    auto sealed = ir::NativeValues::seal_request(transfer::move(next));
    if (std::holds_alternative<ir::Error>(sealed))
        return std::get<ir::Error>(transfer::move(sealed));
    return Candidate{std::get<ir::RequestRef>(transfer::move(sealed)), transfer::move(batch)};
}
}
