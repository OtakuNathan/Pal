#pragma once
#include "variant_access.hpp"
#include "pal_native/utf8_validate.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace pal::native_v1::history {
// Only normalized human semantic values cross this boundary. There is no
// role, replay, arbitrary metadata, tool call, control or reply target.
struct HumanText {
    std::string text;
};
struct HumanInlineImage {
    std::string data_uri, media_type;
};
struct HumanArtifact {
    std::string artifact_id, kind, file_name, summary, status;
    std::vector<std::string> available_actions;
};
using HumanPart = std::variant<HumanText, HumanInlineImage, HumanArtifact>;
enum class HumanBodyCode;
struct HumanBody {
    [[nodiscard]] HumanBodyCode code() const noexcept;
    std::vector<HumanPart> parts;
};
enum class HumanBodyCode { ok, invalid, requires_artifact_exposure };
inline constexpr std::size_t human_text_limit = 1024 * 1024, human_body_limit = 16 * 1024 * 1024,
                             human_part_limit = 256;
// Validate the channel-neutral body before publishing L1. Image values
// are already normalized inline data, never a path, URL fetch or file
// operation. The bound model shape decides media/protocol support.
namespace human_detail {
struct Validation {
    std::size_t total = 0, text_bytes = 0;
    bool artifact = false, content = false;
    bool field(std::string_view value) noexcept {
        if (value.size() > human_body_limit - total || value.find('\0') != value.npos ||
            !utf8::valid_utf8(value))
            return false;
        total += value.size();
        return true;
    }
    template <class T> bool accept(T const* value) noexcept {
        if constexpr (std::is_same_v<T, HumanText>) {
            if (value->text.size() > human_text_limit - text_bytes || !field(value->text))
                return false;
            text_bytes += value->text.size();
            content = content || !value->text.empty();
            return true;
        } else if constexpr (std::is_same_v<T, HumanInlineImage>) {
            auto source = std::string_view(value->data_uri);
            constexpr std::string_view mime_chars =
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789!#$&^_.+-";
            auto type = std::string_view(value->media_type);
            if (!type.starts_with("image/") || type.size() <= 6 || type.size() > 128 ||
                type.substr(6).find_first_not_of(mime_chars) != type.npos || !field(type) ||
                !field(source) || !source.starts_with("data:"))
                return false;
            source.remove_prefix(5);
            if (!source.starts_with(value->media_type))
                return false;
            source.remove_prefix(value->media_type.size());
            constexpr std::string_view marker = ";base64,";
            if (!source.starts_with(marker) || source.size() == marker.size())
                return false;
            source.remove_prefix(marker.size());
            // This checks the normalized data-URI framing only, not the
            // image format or endpoint vision capability.
            auto padding = source.find('=');
            auto payload = source.substr(0, padding);
            constexpr std::string_view base64 =
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            if (payload.empty() || source.size() % 4 ||
                payload.find_first_not_of(base64) != payload.npos ||
                (padding != source.npos &&
                 (source.size() - padding > 2 ||
                  source.substr(padding).find_first_not_of('=') != source.npos)))
                return false;
            content = true;
            return true;
        } else {
            artifact = true;
            content = true;
            if (value->artifact_id.find_first_not_of(" \t\r\n") == value->artifact_id.npos ||
                !field(value->artifact_id) || !field(value->kind) || !field(value->file_name) ||
                !field(value->summary) || !field(value->status) ||
                value->available_actions.size() > human_part_limit)
                return false;
            for (auto it = value->available_actions.begin(); it != value->available_actions.end();
                 ++it)
                if (!field(*it))
                    return false;
            return true;
        }
    }
};
}
inline HumanBodyCode HumanBody::code() const noexcept {
    if (parts.empty() || parts.size() > human_part_limit)
        return HumanBodyCode::invalid;
    human_detail::Validation check;
    for (auto it = parts.begin(); it != parts.end(); ++it) {
        if (!transfer::inspect(&*it, [observer = &check](auto const* item) noexcept {
                return observer->accept(item);
            }))
            return HumanBodyCode::invalid;
    }
    if (!check.content)
        return HumanBodyCode::invalid;
    return check.artifact ? HumanBodyCode::requires_artifact_exposure : HumanBodyCode::ok;
}
struct IngressParts {
    std::string id;
    HumanBody body;
};
}
