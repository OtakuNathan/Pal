#pragma once
#include "../../../include/pal_native/json_write.hpp"
#include "../../../include/pal_native/transfer.hpp"
#include "pal_native/prompt_ir.hpp"
#include "../../../security/fernet.hpp"
#include <charconv>
#include <chrono>
#include <cmath>
#include <optional>
#include <string_view>

namespace pal::native_v1::model::subscription {
inline constexpr std::string_view profile = "openai_chatgpt", issuer = "https://auth.openai.com",
                                  api_url = "https://api.openai.com/v1";
inline constexpr std::string_view direct_scope = "chatgpt.tokens.use.direct",
                                  quota_code = "subscription_sharing_usage_limit_exceeded";
inline constexpr std::string_view refresh_url = "https://auth.openai.com/api/accounts/oauth/token";
struct AccessError {
    std::string code;
};
struct AccessGranted {
    std::string token;
};
struct RefreshNeeded {};
using AccessDecision = std::variant<AccessGranted, RefreshNeeded, AccessError>;
inline bool terminal_refresh(std::string_view code) noexcept {
    return code == "invalid_grant" || code == "invalid_refresh_token" || code == "token_expired" ||
           code == "refresh_token_expired" || code == "refresh_token_invalidated" ||
           code == "refresh_token_reused";
}
template <class T>
concept RecordRead = std::same_as<T, ir::Json const*> || std::same_as<T, ir::Json*> ||
                     std::same_as<T, lease::access::shared_access<ir::Json const>>;
inline bool nonempty(RecordRead auto record, std::string_view key) {
    auto found = record->find(key);
    return found != record->end() && found->is_string() &&
           !found->template get_ref<std::string const&>().empty();
}
inline bool equals(RecordRead auto record, std::string_view key, std::string_view value) {
    auto found = record->find(key);
    return found != record->end() && found->is_string() && *found == value;
}
inline bool flag(RecordRead auto record, std::string_view key) {
    auto found = record->find(key);
    return found != record->end() && found->is_boolean() && found->template get<bool>();
}
inline bool valid_flag(RecordRead auto record, std::string_view key) {
    auto found = record->find(key);
    return found == record->end() || found->is_boolean();
}
inline bool permit(RecordRead auto record) {
    auto scopes = record->find("scopes");
    if (scopes == record->end() || !scopes->is_array())
        return false;
    for (auto it = scopes->begin(); it != scopes->end(); ++it)
        if (it->is_string() && *it == direct_scope)
            return true;
    return false;
}
inline bool ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}
inline std::optional<double> numeric(std::string_view raw) {
    while (!raw.empty() && ascii_space(raw.front()))
        raw.remove_prefix(1);
    while (!raw.empty() && ascii_space(raw.back()))
        raw.remove_suffix(1);
    if (raw.empty())
        return {};
    if (raw.front() == '+')
        raw.remove_prefix(1);
    if (raw.empty())
        return {};
    double result = 0;
    auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + raw.size() || !std::isfinite(result))
        return {};
    return result;
}
inline std::optional<double> number(ir::Json const* value) {
    if (value->is_number()) {
        auto result = value->get<double>();
        if (std::isfinite(result))
            return result;
    }
    if (value->is_string())
        return numeric(value->get_ref<std::string const&>());
    return {};
}
inline std::optional<double> number_at(RecordRead auto value, std::string_view key,
                                       double fallback) {
    auto found = value->find(key);
    return found == value->end() ? std::optional<double>(fallback) : number(&*found);
}
// Provider earliest-refresh timestamps are numeric epochs or ISO-8601
// timestamps. The server's explicit timezone is required; no locale or
// wall-clock timezone inference is made for ambiguous token timestamps.
inline std::optional<double> iso_epoch(std::string_view raw) {
    if (raw.size() < 20 || raw[4] != '-' || raw[7] != '-' ||
        (raw[10] != 'T' && raw[10] != 't' && raw[10] != ' ') || raw[13] != ':' || raw[16] != ':')
        return {};
    auto digits = [raw](std::size_t offset, std::size_t count) -> std::optional<unsigned> {
        unsigned result = 0;
        for (std::size_t i = 0; i < count; ++i) {
            auto c = raw[offset + i];
            if (c < '0' || c > '9')
                return {};
            result = result * 10 + unsigned(c - '0');
        }
        return result;
    };
    auto year = digits(0, 4), month = digits(5, 2), day = digits(8, 2), hour = digits(11, 2),
         minute = digits(14, 2), second = digits(17, 2);
    if (!year || !month || !day || !hour || !minute || !second || !*year || *hour > 23 ||
        *minute > 59 || *second > 59)
        return {};
    auto date = std::chrono::year(int(*year)) / std::chrono::month(*month) / std::chrono::day(*day);
    if (!date.ok())
        return {};
    auto result = double(std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::sys_days(date).time_since_epoch())
                             .count()) +
                  *hour * 3600 + *minute * 60 + *second;
    std::size_t at = 19;
    if (raw[at] == '.') {
        ++at;
        auto start = at;
        double fraction = 0, place = .1;
        while (at < raw.size() && raw[at] >= '0' && raw[at] <= '9') {
            fraction += (raw[at++] - '0') * place;
            place *= .1;
        }
        if (at == start || at == raw.size())
            return {};
        result += fraction;
    }
    if ((raw[at] == 'Z' || raw[at] == 'z') && at + 1 == raw.size())
        return result;
    if ((raw[at] != '+' && raw[at] != '-') || at + 6 != raw.size() || raw[at + 3] != ':')
        return {};
    auto zone_hour = digits(at + 1, 2), zone_minute = digits(at + 4, 2);
    if (!zone_hour || !zone_minute || *zone_hour > 23 || *zone_minute > 59)
        return {};
    auto zone = *zone_hour * 3600 + *zone_minute * 60;
    return raw[at] == '+' ? result - zone : result + zone;
}
inline std::optional<double> refresh_epoch(ir::Json const* tokens) {
    auto found = tokens->find("earliest_refresh_at");
    if (found == tokens->end() || found->is_null())
        return 0.;
    if (auto parsed = number(&*found))
        return parsed;
    if (found->is_string())
        return iso_epoch(found->get_ref<std::string const&>());
    return {};
}
inline AccessDecision assess(lease::access::shared_access<ir::Json const> record,
                             std::string account, double now, bool allow_paused, bool may_refresh) {
    if (!record->is_object() || !equals(record, "auth_provider", profile) ||
        !equals(record, "issuer", issuer) || !equals(record, "client_id", account) ||
        account.empty() || !nonempty(record, "subject") || !nonempty(record, "refresh_token") ||
        !nonempty(record, "access_token") || !valid_flag(record, "needs_reauthorization") ||
        !valid_flag(record, "usage_paused") || flag(record, "needs_reauthorization"))
        return AccessError{"reauthorization_required"};
    if (flag(record, "usage_paused") && !allow_paused)
        return AccessError{std::string(quota_code)};
    if (!permit(record))
        return AccessError{"plan_permission_missing"};
    auto expires = number_at(record, "expires_at", 0),
         earliest = number_at(record, "earliest_refresh_at", 0);
    if (!expires || !earliest || !std::isfinite(now))
        return AccessError{"reauthorization_required"};
    if (may_refresh && now >= *expires - 120 && now >= *earliest)
        return RefreshNeeded{};
    if (now >= *expires)
        return AccessError{"token_not_refreshable"};
    return AccessGranted{record->at("access_token").get<std::string>()};
}
inline AccessDecision assess(lease::access::shared_access<ir::Json const> record,
                             std::string account, double now, bool allow_paused) {
    return assess(transfer::move(record), transfer::move(account), now, allow_paused, true);
}
inline std::string form_component(std::string value) {
    security::fernet::Cleansed input(transfer::move(value));
    constexpr char hex[] = "0123456789ABCDEF";
    std::string output;
    for (char raw_byte : input.value) {
        auto c = static_cast<unsigned char>(raw_byte);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~')
            output.push_back(char(c));
        else if (c == ' ')
            output.push_back('+');
        else {
            output.push_back('%');
            output.push_back(hex[c >> 4]);
            output.push_back(hex[c & 15]);
        }
    }
    return output;
}
inline std::variant<std::string, AccessError>
refresh_body(lease::access::shared_access<ir::Json const> record) {
    if (!record->is_object() || !nonempty(record, "client_id") ||
        !nonempty(record, "refresh_token"))
        return AccessError{"reauthorization_required"};
    return "grant_type=refresh_token&client_id=" +
           form_component(record->at("client_id").get<std::string>()) +
           "&refresh_token=" + form_component(record->at("refresh_token").get<std::string>()) +
           "&resource=" + form_component(std::string(api_url));
}
inline ir::Json clear_tokens(ir::Json record) {
    for (auto key : {"access_token", "refresh_token", "id_token"}) {
        if (auto found = record.find(key); found != record.end() && found->is_string()) {
            auto* secret = &found->get_ref<std::string&>();
            if (!secret->empty())
                OPENSSL_cleanse(secret->data(), secret->size());
        }
        record.erase(key);
    }
    wire_json::put(&record, "needs_reauthorization", true);
    return record;
}
inline ir::Json change_pause(ir::Json record, bool paused) {
    if (record.is_object() && !record.empty())
        wire_json::put(&record, "usage_paused", paused);
    return record;
}
inline std::variant<ir::Json, AccessError> apply_tokens(ir::Json record, ir::Json tokens,
                                                        double now) {
    if (!record.is_object() || !tokens.is_object() || !nonempty(&tokens, "access_token") ||
        !nonempty(&tokens, "refresh_token"))
        return AccessError{"invalid_token_response"};
    auto lifetime = number_at(&tokens, "expires_in", 3600), earliest = refresh_epoch(&tokens);
    if (!lifetime || !earliest || !std::isfinite(now + *lifetime))
        return AccessError{"invalid_token_response"};
    std::optional<ir::Json> scopes;
    if (auto found = tokens.find("scope"); found != tokens.end()) {
        if (!found->is_string())
            return AccessError{"invalid_token_response"};
        scopes.emplace(ir::Json::array());
        auto text = std::string_view(found->get_ref<std::string const&>());
        while (!text.empty()) {
            while (!text.empty() && ascii_space(text.front()))
                text.remove_prefix(1);
            if (text.empty())
                break;
            std::size_t count = 0;
            while (count < text.size() && !ascii_space(text[count]))
                ++count;
            scopes->push_back(std::string(text.substr(0, count)));
            text.remove_prefix(count);
        }
    }
    for (auto key : {"access_token", "refresh_token", "id_token"}) {
        auto existing = tokens.find(key);
        if (existing == tokens.end() || existing->is_null() ||
            (existing->is_string() && existing->get_ref<std::string const&>().empty()))
            continue;
        if (!existing->is_string())
            return AccessError{"invalid_token_response"};
    }
    for (auto key : {"access_token", "refresh_token", "id_token"}) {
        if (!nonempty(&tokens, key))
            continue;
        if (auto old = record.find(key); old != record.end() && old->is_string()) {
            auto* secret = &old->get_ref<std::string&>();
            if (!secret->empty())
                OPENSSL_cleanse(secret->data(), secret->size());
        }
        wire_json::put(&record, key, std::exchange(tokens[key], {}));
    }
    wire_json::put(&record, "expires_at", now + *lifetime);
    wire_json::put(&record, "earliest_refresh_at", *earliest);
    if (scopes)
        wire_json::put(&record, "scopes", *transfer::move(scopes));
    wire_json::put(&record, "needs_reauthorization", false);
    return record;
}
}
