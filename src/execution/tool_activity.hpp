#pragma once
#include "pal_native/prompt_ir.hpp"
#include "pal_native/utf8_validate.hpp"

namespace pal::native_v1::execution {
// Only an explicitly opted-in originating workspace receives this projection.
// Build a bounded display copy. Never serialize the original argument object.
inline bool private_activity_key(std::string_view key) {
    std::string normalized;
    for (unsigned char c : key) {
        if (c == '_' || c == '-' || c <= 32)
            continue;
        normalized.push_back(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    for (auto secret :
         {"password", "passwd", "secret", "token", "apikey", "authorization", "cookie", "otp",
          "verificationcode", "smscode", "验证码", "material", "credential", "privatekey"})
        if (normalized.find(secret) != normalized.npos)
            return true;
    return false;
}
struct ArgumentPreview {
    std::size_t remaining = 8192;
    bool clipped = false;
    ir::Json project(ir::Json const& item, unsigned depth = 0) {
        if (depth > 12 || remaining < 16) {
            clipped = true;
            return nullptr;
        }
        remaining -= 16;
        if (item.is_string()) {
            auto const& text = item.get_ref<std::string const&>();
            auto end = utf8::prefix_end(text, remaining);
            clipped |= end < text.size();
            remaining -= end;
            return text.substr(0, end);
        }
        if (!item.is_structured())
            return item;
        auto out = item.is_array() ? ir::Json::array() : ir::Json::object();
        unsigned count = 0;
        for (auto it = item.begin(); it != item.end(); ++it) {
            if (++count > 100 || remaining < 16) {
                clipped = true;
                break;
            }
            if (item.is_array())
                out.push_back(project(*it, depth + 1));
            else {
                auto const& key = it.key();
                if (key.size() > remaining || key.size() > 256) {
                    clipped = true;
                    break;
                }
                remaining -= key.size();
                if (private_activity_key(key)) {
                    remaining -= std::min(remaining, std::size_t{16});
                    out[key] = "[redacted]";
                } else
                    out[key] = project(*it, depth + 1);
            }
        }
        return out;
    }
};
inline ir::Json activity_start(ir::ToolCall const& call, std::uint64_t id) {
    auto const& args = call.arguments;
    auto it = args.find("arguments");
    if (it == args.end())
        it = args.find("args");
    ArgumentPreview preview;
    auto text = preview.project(call.name == "call_tool" && it != args.end() ? *it : args).dump(2);
    if (text.size() > 8192) {
        text.resize(utf8::prefix_end(text, 8192));
        preview.clipped = true;
    }
    return {{"phase", "started"},
            {"id", id},
            {"arguments", std::move(text)},
            {"arguments_truncated", preview.clipped}};
}
inline ir::Json activity_finish(std::uint64_t id, std::string_view alias,
                                ir::ToolResult const& result) {
    ir::Json facts = {{"phase", "finished"}, {"id", id}};
    if (!result.ok || !result.structured)
        return facts;
    auto const& data = *result.structured;
    if (alias == "edit_file" || alias == "write_file") {
        if (auto p = data.find("patch"); p != data.end() && p->is_string()) {
            auto const& patch = p->get_ref<std::string const&>();
            auto end = utf8::prefix_end(patch, 16384);
            facts["patch"] = patch.substr(0, end);
            facts["patch_truncated"] = end < patch.size();
        }
    } else if (alias == "run_shell") {
        auto status = data.find("status"), session = data.find("session_id");
        if (status != data.end() && (*status == "running" || *status == "terminating") &&
            session != data.end() && session->is_number_integer()) {
            facts["background"] = true;
            facts["session_id"] = *session;
        }
    }
    return facts;
}
}
