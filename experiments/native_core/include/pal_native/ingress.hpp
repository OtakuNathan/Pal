#pragma once
#include <memory>
#include <string>
#include <variant>

namespace pal::native_v1::history {
struct IngressText {
    std::string id, text, metadata;
    std::string semantic_kind{};
};
struct InvalidIngress {};
using IngressMessage = std::variant<IngressText, std::string, InvalidIngress>;
struct InterjectionMember {
    IngressMessage input;
    std::string created_at;
};
struct RegisteredIngress {
    std::string event_id;
    InterjectionMember message;
};
// FF admission, a detached prefix and a cold channel reader can outlive one another.
using RegisteredBody = std::shared_ptr<const RegisteredIngress>;
}
