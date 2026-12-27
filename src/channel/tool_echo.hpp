#pragma once
#include "../include/pal_native/json_write.hpp"
#include "pal_native/prompt_ir.hpp"
#include <cstdint>
#include <string>
#include <string_view>

namespace pal::native_v1::channel {
// Only detached display data crosses the mailbox. A workspace can also
// receive a bounded, redacted preview, never the original call or a borrow.
enum class EchoCode { ready, malformed, oversized, stale };
struct ToolEcho {
    EchoCode code = EchoCode::stale;
    std::string tag{}, dedupe{};
    ir::Json payload{};
    std::uint64_t round{};
    std::string tool_name{};
    bool ok{};
    std::uint64_t elapsed_ms{};
    ir::Json activity{};
    ir::Json frame() && {
        auto value = ir::Json::object();
        wire_json::put(&value, "type", "tool_echo");
        wire_json::put(&value, "round", round);
        wire_json::put(&value, "tool_name", std::exchange(tool_name, {}));
        if (activity.contains("phase") && activity["phase"] == "started")
            wire_json::put(&value, "ok", nullptr);
        else
            wire_json::put(&value, "ok", ok);
        wire_json::put(&value, "elapsed_ms", elapsed_ms);
        wire_json::put(&value, "tag", std::exchange(tag, {}));
        wire_json::put(&value, "payload",
                       payload.is_null() ? ir::Json::object() : std::exchange(payload, {}));
        if (!activity.is_null())
            wire_json::put(&value, "activity", std::exchange(activity, {}));
        return value;
    }
};
// Bound the channel's copy before allocating it. The input has already been
// validated by IR. Apply the transport byte limit after physical encoding too.
struct EchoBudget {
    std::size_t bytes = 24 * 1024;
    bool fits(ir::Json::const_iterator node, unsigned depth = 0) noexcept {
        if (depth > 12 || bytes < 16)
            return false;
        bytes -= 16;
        if (node->is_string()) {
            auto size = node->get_ref<std::string const&>().size();
            if (size > bytes)
                return false;
            bytes -= size;
        } else if (node->is_structured()) {
            for (auto it = node->begin(); it != node->end(); ++it) {
                if (node->is_object()) {
                    if (it.key().size() > bytes)
                        return false;
                    bytes -= it.key().size();
                }
                if (!fits(it, depth + 1))
                    return false;
            }
        }
        return true;
    }
};
// Visit only the committed result. The lease is scoped to this call and
// the mailbox receives detached public fields, never the private result.
inline ToolEcho capture_echo(lease::access::shared_access<ir::ToolResult const> result,
                             std::string_view tag, std::uint64_t round) {
    if (result->name.empty() || result->name.size() > 256)
        return {EchoCode::malformed};
    auto receipt =
        ToolEcho{EchoCode::ready, std::string(tag), {}, {}, round, result->name, result->ok};
    if (!result->ok || !result->structured || tag.empty())
        return receipt;
    auto primary = result->structured->find("channel_event");
    auto event = primary == result->structured->end() ? result->structured->find("echo") : primary;
    if (event == result->structured->end())
        return receipt;
    if (!event->is_object())
        return {EchoCode::malformed};
    auto name = event->find("tag"), payload = event->find("payload"),
         key = event->find("dedupe_key");
    if (name == event->end() || !name->is_string() || name->get_ref<std::string const&>() != tag ||
        payload == event->end() || !payload->is_object())
        return {EchoCode::malformed};
    if (key != event->end()) {
        if (!key->is_string())
            return {EchoCode::malformed};
        std::string_view dedupe = key->get_ref<std::string const&>();
        if (dedupe.size() > 128 || dedupe.find('\0') != dedupe.npos)
            return {EchoCode::malformed};
        receipt.dedupe.assign(dedupe);
    }
    if (!EchoBudget{}.fits(payload))
        return {EchoCode::oversized};
    wire_json::replace(&receipt.payload, *payload);
    return receipt;
}
}
