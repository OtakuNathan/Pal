#pragma once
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
        value["type"] = "tool_echo";
        value["round"] = round;
        value["tool_name"] = std::move(tool_name);
        if (activity.contains("phase") && activity["phase"] == "started")
            value["ok"] = nullptr;
        else
            value["ok"] = ok;
        value["elapsed_ms"] = elapsed_ms;
        value["tag"] = std::move(tag);
        value["payload"] = payload.is_null() ? ir::Json::object() : std::move(payload);
        if (!activity.is_null())
            value["activity"] = std::move(activity);
        return value;
    }
};
// Bound the channel's copy before allocating it. The input has already been
// validated by IR. Apply the transport byte limit after physical encoding too.
inline bool echo_fits(ir::Json const& node, std::size_t& bytes, unsigned depth = 0) noexcept {
    if (depth > 12 || bytes < 16)
        return false;
    bytes -= 16;
    if (node.is_string()) {
        auto size = node.get_ref<std::string const&>().size();
        if (size > bytes)
            return false;
        bytes -= size;
    } else if (node.is_structured()) {
        for (auto it = node.begin(); it != node.end(); ++it) {
            if (node.is_object()) {
                if (it.key().size() > bytes)
                    return false;
                bytes -= it.key().size();
            }
            if (!echo_fits(*it, bytes, depth + 1))
                return false;
        }
    }
    return true;
}
// Channel-side projection. The transient reference exists only inside
// OwnerCell::read's scoped read lease. Never materialise the private result.
inline ToolEcho capture_echo(ir::ToolResult const& result, std::string_view tag,
                             std::uint64_t round) {
    // Every committed result has a small public receipt. A declaration only
    // grants access to extra facts, never to the result body or failure details.
    if (result.name.empty() || result.name.size() > 256)
        return {EchoCode::malformed};
    auto receipt =
        ToolEcho{EchoCode::ready, std::string(tag), {}, {}, round, result.name, result.ok};
    if (!result.ok || !result.structured || tag.empty())
        return receipt;
    auto const& data = *result.structured;
    auto event = data.find("channel_event");
    if (event == data.end())
        event = data.find("echo");
    if (event == data.end())
        return receipt;
    if (!event->is_object())
        return {EchoCode::malformed};
    auto name = event->find("tag"), payload = event->find("payload"),
         key = event->find("dedupe_key");
    if (name == event->end() || !name->is_string() || name->get_ref<std::string const&>() != tag ||
        payload == event->end() || !payload->is_object())
        return {EchoCode::malformed};
    std::string_view dedupe;
    if (key != event->end()) {
        if (!key->is_string())
            return {EchoCode::malformed};
        dedupe = key->get_ref<std::string const&>();
        if (dedupe.size() > 128 || dedupe.find('\0') != dedupe.npos)
            return {EchoCode::malformed};
    }
    std::size_t budget = 24 * 1024;
    if (!echo_fits(*payload, budget))
        return {EchoCode::oversized};
    receipt.dedupe = dedupe;
    receipt.payload = *payload;
    return receipt;
}
}
