#include "closed_wire_encoder.hpp"
// White-box fixture only. Compile the private converter into this executable
// without adding an export or changing the installed shape/host contract.
// The independently loaded production image is the byte oracle.
#if PAL_PROBE_openai_response
#include "../../../src/model/shapes/openai_response.cpp"
#elif PAL_PROBE_openai_completion
#include "../../../src/model/shapes/openai_completion.cpp"
#elif PAL_PROBE_gemini_interactions
#include "../../../src/model/shapes/gemini_interactions.cpp"
#elif PAL_PROBE_anthropic_messages
#include "../../../src/model/shapes/anthropic_messages.cpp"
#else
#error Select one closed wire fixture
#endif
namespace pal::native_v1::receipt_probe {
#if PAL_PROBE_openai_response
using Shape = model::shapes::ResponsesConverter;
Contract contract() noexcept {
    return {Layout::responses, Shape::shape, "input"};
}
#elif PAL_PROBE_openai_completion
using Shape = model::shapes::CompletionConverter;
Contract contract() noexcept {
    return {Layout::chat, Shape::shape, "messages"};
}
#elif PAL_PROBE_gemini_interactions
using Shape = model::shapes::GeminiConverter;
Contract contract() noexcept {
    return {Layout::interactions, Shape::shape, "input"};
}
#elif PAL_PROBE_anthropic_messages
using Shape = model::shapes::AnthropicConverter;
Contract contract() noexcept {
    return {Layout::messages, Shape::shape, "messages"};
}
#endif
namespace {
struct Storage {
    std::optional<std::vector<std::size_t>> ends;
    std::optional<http::UploadChunk> pin;
    http::UploadChunk seal(std::string bytes) {
        return http::Pool::seal_upload_chunk(transfer::move(bytes));
    }
    void closed_run(http::UploadChunk sealed, std::vector<std::size_t> offsets) {
        pin.emplace(transfer::move(sealed));
        ends.emplace(transfer::move(offsets));
    }
};
bool supported(ir::Message const* msg) {
    if (msg->replay || msg->state != ir::State::complete || msg->parts.empty())
        return false;
    switch (msg->role) {
    case ir::Role::user:
        return msg->parts.size() == 1 && std::holds_alternative<ir::Text>(msg->parts.front());
    case ir::Role::assistant:
    case ir::Role::tool:
        for (auto part = msg->parts.begin(); part != msg->parts.end(); ++part) {
            if (msg->role == ir::Role::tool) {
                if (!std::holds_alternative<ir::ToolResult>(*part))
                    return false;
            } else if (!std::holds_alternative<ir::Text>(*part) &&
                       !std::holds_alternative<ir::ToolCall>(*part))
                return false;
        }
        return true;
    default:
        return false;
    }
}
}
Result encode(ir::MessageBatch source, std::size_t previous_items) {

    model::EndpointConfig config{};
    Shape::ProjectionState state{};
#if PAL_PROBE_openai_response
    auto* lane = &state.input;
#elif PAL_PROBE_gemini_interactions
    auto* lane = &state.steps;
#else
    auto* lane = &state.messages;
#endif
    lane->frozen_items = previous_items;
    if (!source || source->empty())
        return Refusal::unsupported;
    if (source->front().role != ir::Role::user || source->back().role != ir::Role::assistant)
        return Refusal::unsupported;
    auto storage = flux_foundry::make_lite_ptr<Storage>();
    model::IoPort<model::WireStorage> port(storage);
    std::vector<std::size_t> spans;
    spans.reserve(source->size());
    for (std::size_t i = 0; i < source->size(); ++i) {
        if (!supported(&source->at(i)))
            return Refusal::unsupported;
        // For these layouts the probe accepts text before calls only.
        if (source->at(i).role == ir::Role::assistant) {
            auto* parts = &source->at(i).parts;
            for (std::size_t k = 0; k < parts->size(); ++k)
                if (auto* text = std::get_if<ir::Text>(&parts->at(k));
                    text && (k || text->text.empty()))
                    return Refusal::unsupported;
        }
        auto slice = ir::MessageSlice::select(source, i, 1);
        auto* selected = std::get_if<ir::MessageSlice>(&slice);
        auto start = lane->tail.size();
        if (!selected || Shape::append_projection(&config, &state, selected->view().messages()))
            return Refusal::projection;
        if (lane->tail.size() <= start)
            return Refusal::unsupported;
        spans.push_back(lane->tail.size());
    }
#if PAL_PROBE_anthropic_messages
    // The ordinary cache retains the last row for a possible same-role
    // continuation. Seal only with an explicit assistant -> user fence.
    if (state.economic || !state.system.empty() || lane->tail.back().at("role") != "assistant" ||
        lane->freeze(port.get(), false, false))
        return Refusal::freeze;
#else
    if (Shape::freeze_projection(&state, port.get(), false))
        return Refusal::freeze;
#endif
    if (lane->frozen.size() != 1 || !storage->pin ||
        !storage->pin->shares_backing(lane->frozen.front()) || !storage->ends ||
        storage->ends->size() != spans.back())
        return Refusal::freeze;
    return Encoded{transfer::move(source), *std::exchange(storage->pin, std::nullopt),
                   *std::exchange(storage->ends, std::nullopt), transfer::move(spans)};
}
}
