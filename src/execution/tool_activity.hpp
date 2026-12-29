#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "pal_native/prompt_ir.hpp"
#include "pal_native/utf8_validate.hpp"

namespace pal::native_v1::execution {
// Only an explicitly opted-in originating workspace receives this projection.
// Build a bounded display copy. Never serialize the original argument object.
inline bool private_activity_key(std::string_view key) {
    std::string normalized;
    for (char raw_byte : key) {
        auto c = static_cast<unsigned char>(raw_byte);
        if (c == '_' || c == '-' || c <= 32)
            continue;
        normalized.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : raw_byte);
    }
    for (auto secret :
         {"password", "passwd", "secret", "token", "apikey", "authorization", "cookie", "otp",
          "verificationcode", "smscode", "验证码", "material", "credential", "privatekey"})
        if (normalized.find(secret) != normalized.npos)
            return true;
    return false;
}
using ActivityArguments = lease::access::shared_access<ir::Json const>;
struct ArgumentPreview {
    std::size_t remaining = 8192;
    bool clipped = false;
    template <class View> ir::Json project(View item, unsigned depth) {
        if (depth > 12 || remaining < 16) {
            clipped = true;
            return nullptr;
        }
        remaining -= 16;
        if (item->is_string()) {
            std::string_view text = item->template get_ref<std::string const&>();
            auto end = utf8::prefix_end(text, remaining);
            clipped |= end < text.size();
            remaining -= end;
            return std::string(text.substr(0, end));
        }
        if (!item->is_structured()) {
            if constexpr (std::is_same_v<View, ActivityArguments>)
                return item.clone();
            else
                return *item;
        }
        auto out = item->is_array() ? ir::Json::array() : ir::Json::object();
        unsigned count = 0;
        for (auto it = item->begin(); it != item->end(); ++it) {
            if (++count > 100 || remaining < 16) {
                clipped = true;
                break;
            }
            if (item->is_array())
                out.push_back(project(it, depth + 1));
            else {
                std::string_view key = it.key();
                if (key.size() > remaining || key.size() > 256) {
                    clipped = true;
                    break;
                }
                remaining -= key.size();
                if (private_activity_key(key)) {
                    remaining -= std::min(remaining, std::size_t{16});
                    wire_json::put(&out, it.key(), "[redacted]");
                } else
                    wire_json::put(&out, it.key(), project(it, depth + 1));
            }
        }
        return out;
    }
};
inline ir::Json activity_start(std::string_view name, ActivityArguments args, std::uint64_t id) {
    auto primary = args->find("arguments");
    auto it = primary == args->end() ? args->find("args") : primary;
    ArgumentPreview preview;
    auto text = (name == "call_tool" && it != args->end() ? preview.project(it, 0)
                                                          : preview.project(args, 0))
                    .dump(2);
    if (text.size() > 8192) {
        text.resize(utf8::prefix_end(text, 8192));
        preview.clipped = true;
    }
    return {{"phase", "started"},
            {"id", id},
            {"arguments", transfer::move(text)},
            {"arguments_truncated", preview.clipped}};
}
inline ir::Json activity_finish(std::uint64_t id, std::string_view alias,
                                lease::access::shared_access<ir::ToolResult const> result) {
    ir::Json facts = {{"phase", "finished"}, {"id", id}};
    if (!result->ok || !result->structured)
        return facts;
    if (alias == "edit_file" || alias == "write_file") {
        if (auto p = result->structured->find("patch");
            p != result->structured->end() && p->is_string()) {
            std::string_view patch = p->get_ref<std::string const&>();
            auto end = utf8::prefix_end(patch, 16384);
            wire_json::put(&facts, "patch", patch.substr(0, end));
            wire_json::put(&facts, "patch_truncated", end < patch.size());
        }
    } else if (alias == "run_shell") {
        auto status = result->structured->find("status"),
             session = result->structured->find("session_id");
        if (status != result->structured->end() &&
            (*status == "running" || *status == "terminating") &&
            session != result->structured->end() && session->is_number_integer()) {
            wire_json::put(&facts, "background", true);
            wire_json::put(&facts, "session_id", *session);
        }
    }
    return facts;
}
}
