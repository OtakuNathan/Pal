#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/cache_configuration_values.hpp"
#include "pal_native/text_trim.hpp"
#include "pal_native/utf8_validate.hpp"
#include "compact_unicode_decimal.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include <array>

namespace pal::native_v1::model::cache_configuration {
inline constexpr std::array<std::string_view, 4> keys{
    "cache_policy_mode", "cache_warm_deadline_enabled", "cache_warm_deadline_lead_seconds",
    "cache_warm_deadline_min_prefix_tokens"};
// The legacy persisted values use Python's decimal integer domain, not
// wire uint64. Keep canonical decimal digits; never round through double.
inline std::optional<std::string> decimal(std::string raw) {
    if (!utf8::valid_utf8(raw) || raw.find_first_of("\x1c\x1d\x1e\x1f") != raw.npos)
        return {};
    auto input = text::strip(transfer::move(raw));
    if (input.empty())
        return {};
    bool negative = input.front() == '-';
    std::size_t pos = input.front() == '+' || negative ? 1 : 0;
    std::string digits;
    bool need_digit = true;
    while (pos < input.size()) {
        auto cp = utf8::consume_scalar(input, &pos);
        if (cp == '_') {
            if (need_digit)
                return {};
            need_digit = true;
            continue;
        }
        auto digit = std::optional<unsigned>{};
        for (auto range : compact::unicode_decimal_ranges)
            if (cp >= range.first && cp <= range.second) {
                digit.emplace((cp - range.first) % 10);
                break;
            }
        if (!digit || digits.size() == 4300)
            return {};
        digits.push_back(static_cast<char>('0' + *digit));
        need_digit = false;
    }
    if (need_digit)
        return {};
    auto first = digits.find_first_not_of('0');
    if (first == digits.npos)
        return "0";
    digits.erase(0, first);
    if (negative)
        digits.insert(0, 1, '-');
    return digits;
}
inline bool at_least(std::string_view number, std::string_view minimum) noexcept {
    return !number.empty() && number.front() != '-' &&
           (number.size() > minimum.size() ||
            (number.size() == minimum.size() && number >= minimum));
}
inline std::string resolved_integer(std::optional<std::string> value, std::string minimum,
                                    std::string fallback) {
    auto parsed = value ? decimal(*transfer::move(value)) : std::nullopt;
    if (!parsed)
        return fallback;
    return at_least(*parsed, minimum) ? *transfer::move(parsed) : transfer::move(minimum);
}
inline bool resolved_bool(std::optional<std::string> value) {
    auto normalized = value ? text::strip(*transfer::move(value)) : std::string{};
    for (auto ch = normalized.begin(); ch != normalized.end(); ++ch)
        if (*ch >= 'A' && *ch <= 'Z')
            *ch = static_cast<char>(*ch + ('a' - 'A'));
    return normalized != "0" && normalized != "false" && normalized != "no" &&
           normalized != "off" && normalized != "disabled";
}
inline std::optional<View> project(std::vector<settings::Expectation> rows) {
    if (rows.size() != keys.size())
        return {};
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (rows[i].key != keys[i])
            return {};
    return View{rows[0].value == "keep-alive" ? Mode::keep_alive : Mode::reminder,
                resolved_bool(std::exchange(rows[1].value, {})),
                resolved_integer(std::exchange(rows[2].value, {}), "30", "300"),
                resolved_integer(std::exchange(rows[3].value, {}), "1024", "32768")};
}
inline std::optional<settings::SnapshotCommand> command(Patch patch, std::string timestamp) {
    settings::SnapshotCommand result;
    for (auto key : keys)
        result.keys.emplace_back(key);
    if (patch.empty())
        return result;
    if (timestamp.empty())
        return {};
    if (patch.mode)
        result.writes.push_back(
            {std::string(keys[0]), *patch.mode == Mode::keep_alive ? "keep-alive" : "reminder"});
    if (patch.enabled)
        result.writes.push_back({std::string(keys[1]), *patch.enabled ? "true" : "false"});
    auto number = [out = &result](std::optional<std::string> value, std::size_t index,
                                  std::string_view minimum) {
        if (!value)
            return true;
        auto parsed = decimal(*transfer::move(value));
        if (!parsed || !at_least(*parsed, minimum))
            return false;
        out->writes.push_back({std::string(keys[index]), *transfer::move(parsed)});
        return true;
    };
    if (!number(std::exchange(patch.lead_seconds, {}), 2, "30") ||
        !number(std::exchange(patch.min_prefix_tokens, {}), 3, "1024"))
        return {};
    result.timestamp.assign(transfer::move(timestamp));
    return result;
}
inline Receipt complete(settings::SnapshotReceipt value, bool writing) {
    if (!value.storage)
        return {transfer::move(value).storage, {}, {}};
    auto expected = writing ? settings::Extent::committed : settings::Extent::not_applied;
    auto current = project(std::exchange(value.current, {}));
    auto previous = writing ? project(std::exchange(value.previous, {})) : current;
    if (value.storage.extent != expected || !current || !previous ||
        (!writing && !value.previous.empty())) {
        value.storage.code = settings::Code::invalid;
        return {transfer::move(value).storage, {}, {}};
    }
    return {transfer::move(value).storage, transfer::move(previous), transfer::move(current)};
}
}
