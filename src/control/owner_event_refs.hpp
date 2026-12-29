#pragma once
#include "pal_native/transfer.hpp"
#include <cstdint>
#include <string>

namespace pal::native_v1::control {
// The boundary adapter proves the typed envelope and payload provenance.
// Native classification never accepts slash/control syntax from model output.
struct EventIngress {
    std::string kind, source;
    bool direct, channel_envelope, control_action;
};
enum class IngressOwnerKind : unsigned { user, control, ordinary };
struct IngressClassification {
    IngressOwnerKind kind = IngressOwnerKind::ordinary;
    bool admitted = false;
};
struct IngressReference {
    std::uint64_t reference = 0;
    IngressClassification classification;
};
class OwnerEventRefs final {
    std::uint64_t next_ = 1;

  public:
    static IngressClassification classify(EventIngress input) noexcept {
        auto channel = input.source == "channel" && input.channel_envelope;
        if (input.direct && input.kind != "user.message")
            return {};
        if (input.kind == "user.message")
            return {channel ? IngressOwnerKind::user : IngressOwnerKind::ordinary, channel};
        if (input.kind == "slash_command" || input.kind == "interaction_result")
            return {channel ? IngressOwnerKind::control : IngressOwnerKind::ordinary, channel};
        if (input.kind == "control.action") {
            auto trusted = input.source == "control" && input.control_action;
            return {trusted ? IngressOwnerKind::control : IngressOwnerKind::ordinary, trusted};
        }
        return {IngressOwnerKind::ordinary, !input.direct};
    }
    [[nodiscard]] IngressReference allocate(EventIngress input) noexcept {
        if (!next_)
            return {};
        return {next_++, classify(transfer::move(input))};
    }
};
}
