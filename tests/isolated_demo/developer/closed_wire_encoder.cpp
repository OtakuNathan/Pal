#include "closed_wire_encoder.hpp"
#include <filesystem>
namespace pal::native_v1::receipt_probe {
namespace receipt = model::closed_receipt;
Contract contract() noexcept {
#if PAL_PROBE_openai_response
    return {Layout::responses, "openai_response", "input"};
#elif PAL_PROBE_openai_completion
    return {Layout::chat, "openai_completion", "messages"};
#elif PAL_PROBE_gemini_interactions
    return {Layout::interactions, "gemini_interactions", "input"};
#elif PAL_PROBE_anthropic_messages
    return {Layout::messages, "anthropic_messages", "messages"};
#else
#error Select a closed wire fixture
#endif
}
bool Encoder::open(std::string_view executable, Boundary boundary) {
    const auto expected = contract();
    std::error_code error;
    auto path = std::filesystem::canonical(std::filesystem::path(executable), error);
    if (error)
        return false;
    auto image = path.parent_path() / (std::string("pal_model_") + expected.shape + ".so");
    return owner.bind(image.c_str(), expected.shape, expected.layout, boundary);
}
}
