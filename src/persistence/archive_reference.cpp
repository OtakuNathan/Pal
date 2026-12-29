#include "../include/pal_native/transfer.hpp"
#include "pal_native/archive_reference.hpp"
#include "pal_native/archive_calendar.hpp"
#include "values.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <map>
#include <string_view>
#include <vector>

#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive reference must compile without exceptions
#endif

namespace pal::native_v1::persistence::archive_reference {
namespace {
using Json = nlohmann::ordered_json;
constexpr std::size_t transfer_limit = 256ull * 1024 * 1024;
bool truthy(Json const* value) {
    if (value->is_null())
        return false;
    if (value->is_boolean())
        return value->get<bool>();
    if (value->is_number())
        return *value != 0;
    if (value->is_string())
        return !value->get_ref<std::string const&>().empty();
    return !value->empty();
}
bool valid_row(Json const* row) {
    return row->is_object() && row->contains("message_id") && (*row)["message_id"].is_string() &&
           row->contains("timestamp") && row->contains("redacted") &&
           (*row)["redacted"].is_boolean() && row->contains("text") && (*row)["text"].is_string();
}
// Exact portable compact sorted JSON spelling for finite binary64.
// Use shortest round-trip digits, with Python's fixed/exponent cutoffs.
bool append_float(double value, std::string* out) {
    if (!std::isfinite(value))
        return false;
    std::array<char, 64> buffer{};
    auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                   std::chars_format::general);
    if (converted.ec != std::errc{})
        return false;
    std::string_view raw(buffer.data(), converted.ptr);
    if (raw.starts_with('-')) {
        *out += '-';
        raw.remove_prefix(1);
    }
    auto e = raw.find_first_of("eE");
    auto mantissa = raw.substr(0, e);
    int exponent = 0;
    if (e != raw.npos) {
        auto field = raw.substr(e + 1);
        if (field.starts_with('+'))
            field.remove_prefix(1);
        auto parsed = std::from_chars(field.data(), field.data() + field.size(), exponent);
        if (parsed.ec != std::errc{} || parsed.ptr != field.data() + field.size())
            return false;
    }
    auto dot = mantissa.find('.');
    auto before = dot == mantissa.npos ? mantissa.size() : dot;
    std::string digits;
    for (char c : mantissa)
        if (c != '.')
            digits += c;
    auto nonzero = digits.find_first_not_of('0');
    if (nonzero == digits.npos) {
        *out += "0.0";
        return true;
    }
    exponent += static_cast<int>(before) - 1 - static_cast<int>(nonzero);
    digits.erase(0, nonzero);
    while (digits.size() > 1 && digits.back() == '0')
        digits.pop_back();
    if (exponent >= -4 && exponent < 16) {
        auto position = exponent + 1;
        if (position <= 0) {
            *out += "0.";
            out->append(static_cast<std::size_t>(-position), '0');
            *out += digits;
        } else if (static_cast<std::size_t>(position) >= digits.size()) {
            *out += digits;
            out->append(static_cast<std::size_t>(position) - digits.size(), '0');
            *out += ".0";
        } else {
            out->append(digits, 0, static_cast<std::size_t>(position));
            *out += '.';
            out->append(digits, static_cast<std::size_t>(position));
        }
    } else {
        *out += digits.front();
        if (digits.size() > 1) {
            *out += '.';
            out->append(digits, 1);
        }
        *out += 'e';
        *out += exponent < 0 ? '-' : '+';
        auto magnitude = std::to_string(exponent < 0 ? -exponent : exponent);
        if (magnitude.size() < 2)
            *out += '0';
        *out += magnitude;
    }
    return true;
}
bool append_canonical(Json const* value, std::string* out, unsigned depth) {
    if (depth > 1024 || out->size() > transfer_limit)
        return false;
    if (value->is_number_float())
        return append_float(value->get<double>(), out) && out->size() <= transfer_limit;
    if (value->is_object()) {
        std::vector<std::string_view> keys;
        keys.reserve(value->size());
        for (auto it = value->begin(); it != value->end(); ++it)
            keys.push_back(it.key());
        std::sort(keys.begin(), keys.end());
        *out += '{';
        bool first = true;
        for (auto key : keys) {
            if (!first)
                *out += ',';
            first = false;
            if (!valid_utf8(key))
                return false;
            *out += Json(std::string(key)).dump();
            *out += ':';
            if (!append_canonical(&*value->find(key), out, depth + 1))
                return false;
        }
        *out += '}';
    } else if (value->is_array()) {
        *out += '[';
        bool first = true;
        for (auto item = value->cbegin(); item != value->cend(); ++item) {
            if (!first)
                *out += ',';
            first = false;
            if (!append_canonical(&*item, out, depth + 1))
                return false;
        }
        *out += ']';
    } else {
        if (value->is_discarded() || value->is_binary() ||
            (value->is_string() && !valid_utf8(value->get_ref<std::string const&>())))
            return false;
        *out += value->dump();
    }
    return out->size() <= transfer_limit;
}
struct TimeRange {
    std::optional<std::int64_t> first, last;
    std::string start, end;
    void add(std::int64_t instant, std::string_view spelling) {
        if (!first || instant < *first) {
            first.emplace(instant);
            start.assign(spelling);
        }
        if (!last || instant > *last) {
            last.emplace(instant);
            end.assign(spelling);
        }
    }
    Json start_value() const {
        return first ? Json(start) : Json(nullptr);
    }
    Json end_value() const {
        return last ? Json(end) : Json(nullptr);
    }
};
struct DayRange {
    std::string first_id, last_id;
    std::size_t count{};
    TimeRange times;
};
std::string path(std::string_view directory, std::string_view day) {
    std::string path;
    if (directory != ".") {
        path.append(directory);
        if (!directory.ends_with('/'))
            path.push_back('/');
    }
    path.append(day);
    path.append(".jsonl");
    return path;
}
}
Prepared prepare(Request request, Json rows) noexcept {
    if (request.operation.empty() || request.incarnation.empty() || request.stamp.empty() ||
        request.directory.empty() || !rows.is_array() || !valid_utf8(request.operation) ||
        !valid_utf8(request.incarnation) || !valid_utf8(request.stamp) ||
        !valid_utf8(request.directory))
        return {Code::invalid, {}, {}};
    archive_calendar::Query query{request.timezone, {}};
    query.timestamps.reserve(rows.size());
    bool all_known = !rows.empty(), legacy = false;
    for (auto row = rows.cbegin(); row != rows.cend(); ++row) {
        if (!valid_row(&*row))
            return {Code::invalid, {}, {}};
        auto const* stamp = &(*row)["timestamp"];
        all_known &= truthy(stamp);
        legacy |= !stamp->is_string();
        if (stamp->is_string())
            query.timestamps.emplace_back(stamp->get<std::string>());
        else
            query.timestamps.emplace_back();
    }
    // The explicit historical comparison edge is not a fallback for a
    // failed normal preparation. It preserves Python's old mixed-value sort.
    if (all_known && legacy)
        return {Code::legacy_comparison, {}, {}};
    auto calendar = archive_calendar::resolve_timed(transfer::move(query));
    if (calendar.code != archive_calendar::Code::ok)
        return {calendar.code == archive_calendar::Code::invalid_zone ? Code::invalid_zone
                                                                      : Code::calendar_range,
                {},
                {}};
    if (calendar.days.size() != rows.size() || calendar.micros.size() != rows.size())
        return {Code::invalid, {}, {}};
    std::map<std::string, DayRange, std::less<>> days;
    TimeRange total;
    std::size_t known = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto* row = &rows[i];
        auto* day = &days[calendar.days[i]];
        auto const* id = &(*row)["message_id"].get_ref<std::string const&>();
        if (!day->count)
            day->first_id.assign(*id);
        day->last_id.assign(*id);
        ++day->count;
        if (calendar.micros[i]) {
            auto const* stamp = &(*row)["timestamp"].get_ref<std::string const&>();
            day->times.add(*calendar.micros[i], *stamp);
            total.add(*calendar.micros[i], *stamp);
            ++known;
        }
        row->update(
            Json{{"conversation_id", request.incarnation}, {"archive_op_id", request.operation}});
    }
    auto ranges = Json::array();
    for (auto day = days.cbegin(); day != days.cend(); ++day)
        ranges.push_back({{"path", path(request.directory, day->first)},
                          {"first_message_id", day->second.first_id},
                          {"last_message_id", day->second.last_id},
                          {"record_count", day->second.count},
                          {"start", day->second.times.start_value()},
                          {"end", day->second.times.end_value()}});
    Json header{{"conversation_id", request.incarnation},
                {"compact_op_id", request.operation},
                {"source_stamp", request.stamp},
                {"conversation_start", total.start_value()},
                {"conversation_end", total.end_value()},
                {"timestamps_missing", rows.size() - known},
                {"record_count", rows.size()},
                {"timezone", request.timezone},
                {"ranges", transfer::move(ranges)}};
    Json batch{{"operation_id", request.operation},
               {"kind", "compact"},
               {"source_incarnation", request.incarnation},
               {"source_stamp", request.stamp},
               {"timezone", request.timezone},
               {"records", transfer::move(rows)}};
    std::string authored;
    if (!append_canonical(&batch, &authored, 0))
        return {authored.size() > transfer_limit ? Code::limit : Code::invalid, {}, {}};
    auto metadata = header.dump();
    if (metadata.size() > transfer_limit)
        return {Code::limit, {}, {}};
    return {
        Code::ok, transfer::move(metadata),
        archive_outbox::PreparedBatch{transfer::move(request).operation, transfer::move(authored)}};
}
ResetPrepared prepare_reset(ResetRequest request, Json rows) noexcept {
    if (request.operation.empty() || request.incarnation.empty() || request.timezone.empty() ||
        !rows.is_array() || !valid_utf8(request.operation) || !valid_utf8(request.incarnation) ||
        !valid_utf8(request.timezone))
        return {Code::invalid, {}, {}};
    bool all_known = !rows.empty(), legacy = false;
    for (auto row = rows.cbegin(); row != rows.cend(); ++row) {
        if (!valid_row(&*row))
            return {Code::invalid, {}, {}};
        auto const* stamp = &(*row)["timestamp"];
        all_known &= truthy(stamp);
        legacy |= !stamp->is_string();
    }
    if (all_known && legacy) {
        auto encoded = rows.dump();
        if (encoded.size() > transfer_limit)
            return {Code::limit, {}, {}};
        return {Code::legacy_comparison, {}, transfer::move(encoded)};
    }
    for (auto row = rows.begin(); row != rows.end(); ++row) {
        row->update(
            Json{{"conversation_id", request.incarnation}, {"archive_op_id", request.operation}});
    }
    Json batch{{"operation_id", request.operation},
               {"kind", "reset"},
               {"source_incarnation", request.incarnation},
               {"timezone", request.timezone},
               {"records", transfer::move(rows)}};
    std::string authored;
    if (!append_canonical(&batch, &authored, 0))
        return {authored.size() > transfer_limit ? Code::limit : Code::invalid, {}, {}};
    return {
        Code::ok,
        archive_outbox::PreparedBatch{transfer::move(request).operation, transfer::move(authored)},
        {}};
}

}
