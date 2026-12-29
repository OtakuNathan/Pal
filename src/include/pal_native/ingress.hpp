#pragma once
#include "pal_native/human_body.hpp"
#if __has_include(<flux_foundry/memory/lite_ptr.h>)
#include <flux_foundry/memory/lite_ptr.h>
#else
#include <memory/lite_ptr.h>
#endif
#include <string>
#include <variant>

namespace pal::native_v1::history {
struct IngressText {
    std::string id, text, metadata;
    std::string semantic_kind{};
};
struct InvalidIngress {};
using IngressMessage = std::variant<IngressText, std::string, InvalidIngress, IngressParts>;
struct InterjectionMember {
    IngressMessage input;
    std::string created_at;
};
struct RegisteredIngress {
    std::string event_id;
    InterjectionMember message;
};
// FF admission, a detached prefix and a cold channel reader can outlive one another.
using RegisteredBody = flux_foundry::lite_ptr<const RegisteredIngress>;
}
