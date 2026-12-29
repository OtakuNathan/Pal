#pragma once
#include <pal_native/model_types.hpp>

namespace pal::native_v1::receipt_probe {
enum class Layout { responses, chat, interactions, messages };
struct Contract {
    Layout layout;
    char const* shape;
    char const* field;
};
Contract contract() noexcept;
// A receipt owns its source batch and the exact sealed run. No external
// offsets, text or substitute message batch enter the fast capture path.
struct Encoded {
    ir::MessageBatch source;
    http::UploadChunk pin;
    std::vector<std::size_t> ends;
    std::vector<std::size_t> message_ends;
};
enum class Refusal { unsupported, projection, freeze };
using Result = std::variant<Encoded, Refusal>;
Result encode(ir::MessageBatch source, std::size_t previous_items);
}
