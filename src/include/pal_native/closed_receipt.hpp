#pragma once
#include "model_types.hpp"

// Optional shape capability. V1 handles only plain, closed user-to-assistant
// blocks with an explicit next-user fence. No tool policy or replay approval
// is implied. The host owns the source and sealed pin. The closed_run callback
// is provisional until encode returns a Run covering the same item count.
namespace pal::native_v1::model::closed_receipt {
enum class Layout { responses, chat, interactions, messages };
enum class Refusal { unsupported, projection, freeze };
struct Run {
    std::vector<std::size_t> message_ends;
};
using Result = std::variant<Run, Refusal>;
#ifdef JSON_NOEXCEPTION
inline constexpr std::uint32_t abi = 1u | (1u << 16);
#else
inline constexpr std::uint32_t abi = 1u;
#endif
struct Image {
    std::uint32_t version;
    std::size_t size;
    char const* shape;
    Layout layout;
    Result (*encode)(ir::MessageBatch, std::size_t, IoPort<WireStorage>) noexcept;
};
// pal_model_closed_receipt_v1 accepts complete turns. The independent
// pal_model_round_receipt_v1 accepts one tool round and no trailing input.
// Use the latter only for immediate generation or an assistant continuation.
// Neither export authorizes adoption across different bindings.
using Entry = Image const* (*)() noexcept;
}
