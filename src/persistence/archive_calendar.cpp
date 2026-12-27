#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/archive_calendar.hpp"
#include "pal_native/utf8_validate.hpp"
#include <cctz/time_zone.h>
#include <chrono>
#include <string_view>

#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive calendar must compile without exceptions
#endif

namespace pal::native_v1::persistence::archive_calendar {
namespace {
using namespace std::chrono;
constexpr auto minimum = sys_days(year{1} / 1 / 1);
constexpr auto maximum = sys_days(year{10000} / 1 / 1);

bool digit(char c) noexcept {
    return c >= '0' && c <= '9';
}
std::optional<unsigned> digits(std::string_view value, std::size_t i, std::size_t count) noexcept {
    if (i > value.size() || count > value.size() - i)
        return {};
    unsigned result = 0;
    for (auto c : value.substr(i, count)) {
        if (!digit(c))
            return {};
        result = result * 10 + static_cast<unsigned>(c - '0');
    }
    return result;
}
struct DatePrefix {
    sys_days date;
    std::size_t end{};
};
sys_days week_one(int y) noexcept {
    auto january = sys_days(year{y} / 1 / 4);
    return january - days(weekday(january).iso_encoding() - 1);
}
std::optional<DatePrefix> date_prefix(std::string_view value) noexcept {
    auto y = digits(value, 0, 4);
    if (!y || !*y || value.size() < 7)
        return {};
    bool extended = value[4] == '-';
    std::size_t i = extended ? 5 : 4;
    if (value[i] == 'W') {
        auto week = digits(value, i + 1, 2);
        if (!week || !*week || *week > 53)
            return {};
        i += 3;
        unsigned weekday_number = 1;
        if (extended && i + 2 <= value.size() && value[i] == '-' && digit(value[i + 1]) &&
            (i + 2 == value.size() || !digit(value[i + 2]))) {
            weekday_number = static_cast<unsigned>(value[i + 1] - '0');
            i += 2;
        } else if (!extended && i < value.size() && digit(value[i])) {
            // In a basic week date, an ASCII digit can be either the weekday
            // or datetime's permissive one-character separator. A single digit
            // before a nonnumeric separator, or an even run with a numeric
            // separator and the clock's digit pairs, identifies the weekday.
            auto end = i;
            while (end < value.size() && digit(value[end]))
                ++end;
            auto count = end - i;
            if (count == 1 || count % 2 == 0) {
                weekday_number = static_cast<unsigned>(value[i] - '0');
                ++i;
            }
        }
        if (!weekday_number || weekday_number > 7)
            return {};
        auto date = week_one(static_cast<int>(*y)) + days(7 * (*week - 1) + weekday_number - 1);
        if (date >= week_one(static_cast<int>(*y) + 1) || date < minimum || date >= maximum)
            return {};
        return DatePrefix{date, i};
    }
    auto month = digits(value, i, 2);
    if (!month)
        return {};
    i += 2;
    if (extended) {
        if (i == value.size() || value[i++] != '-')
            return {};
    }
    auto day = digits(value, i, 2);
    if (!day)
        return {};
    auto date = year{static_cast<int>(*y)} / std::chrono::month{*month} / std::chrono::day{*day};
    if (!date.ok())
        return {};
    return DatePrefix{sys_days(date), i + 2};
}
struct Clock {
    unsigned h{}, m{}, s{}, micros{};
};
std::optional<Clock> clock(std::string_view value, bool empty_fraction = false) noexcept {
    auto h = digits(value, 0, 2);
    if (!h)
        return {};
    Clock result{*h};
    std::size_t i = 2;
    auto at_fraction = [value](std::size_t pos) {
        return pos < value.size() && (value[pos] == '.' || value[pos] == ',');
    };
    if (i < value.size() && !at_fraction(i)) {
        bool colon = value[i] == ':';
        if (colon)
            ++i;
        auto m = digits(value, i, 2);
        if (!m)
            return {};
        result.m = *m;
        i += 2;
        if (i < value.size() && !at_fraction(i)) {
            if (colon) {
                if (value[i++] != ':')
                    return {};
            }
            auto s = digits(value, i, 2);
            if (!s)
                return {};
            result.s = *s;
            i += 2;
        }
    }
    if (at_fraction(i)) {
        ++i;
        if (i == value.size() && !empty_fraction)
            return {};
        unsigned n = 0;
        for (; i < value.size(); ++i) {
            if (!digit(value[i]))
                return {};
            if (n < 6) {
                result.micros = result.micros * 10 + static_cast<unsigned>(value[i] - '0');
                ++n;
            }
        }
        while (n++ < 6)
            result.micros *= 10;
    }
    if (i != value.size())
        return {};
    return result;
}
microseconds duration(Clock value) noexcept {
    return hours(value.h) + minutes(value.m) + seconds(value.s) + microseconds(value.micros);
}
std::optional<sys_time<microseconds>> instant(std::string_view value) noexcept {
    if (!utf8::valid_utf8(value))
        return {};
    auto date = date_prefix(value);
    if (!date || date->end >= value.size())
        return {};
    // fromisoformat accepts one Unicode separator, not only ASCII T.
    auto i = date->end;
    auto separator = static_cast<unsigned char>(value[i]);
    i += separator < 0x80 ? 1 : separator < 0xe0 ? 2 : separator < 0xf0 ? 3 : 4;
    if (i >= value.size())
        return {};
    auto tail = value.substr(i);
    auto zone = tail.find_first_of("Z+-");
    if (zone == std::string_view::npos)
        return {};
    auto time = clock(tail.substr(0, zone), true);
    if (!time || time->h > 23 || time->m > 59 || time->s > 59)
        return {};
    auto instant = sys_time<microseconds>(date->date.time_since_epoch()) + duration(*time);
    if (tail[zone] == 'Z') {
        if (zone + 1 != tail.size())
            return {};
    } else {
        auto parsed = clock(tail.substr(zone + 1));
        if (!parsed)
            return {};
        // Historical datetime normalizes offset components, but ignores a
        // fractional zero-hour/zero-minute/zero-second offset.
        if (parsed->h || parsed->m || parsed->s) {
            auto offset = duration(*parsed);
            if (offset >= hours(24))
                return {};
            return tail[zone] == '-' ? instant + offset : instant - offset;
        }
    }
    return instant;
}
bool valid_zone(std::string_view name) noexcept {
    if (name.empty() || name == "UTC0" || name.starts_with("Fixed/") || name.front() == '/')
        return false;
    while (!name.empty()) {
        auto slash = name.find('/');
        auto part = name.substr(0, slash);
        if (part.empty() || part == "." || part == "..")
            return false;
        for (auto c : part)
            if (!digit(c) && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && c != '_' &&
                c != '-' && c != '+' && c != '.')
                return false;
        if (slash == std::string_view::npos)
            return true;
        name.remove_prefix(slash + 1);
    }
    return false;
}
void fill_digits(std::string* result, std::size_t pos, unsigned value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) {
        (*result)[pos + width - 1 - i] = char('0' + value % 10);
        value /= 10;
    }
}
std::string date_text(int year, unsigned month, unsigned day) {
    std::string result = "0000-00-00";

    fill_digits(&result, 0, static_cast<unsigned>(year), 4);
    fill_digits(&result, 5, month, 2);
    fill_digits(&result, 8, day, 2);
    return result;
}
}
namespace {
TimedReceipt resolve_impl(Query value, bool timed) noexcept {
    cctz::time_zone zone;
    if (!valid_zone(value.timezone) || !cctz::load_time_zone(value.timezone, &zone))
        return {Code::invalid_zone, 0, {}, {}};
    TimedReceipt result;
    result.days.reserve(value.timestamps.size());
    if (timed)
        result.micros.reserve(value.timestamps.size());
    for (auto stamp = value.timestamps.cbegin(); stamp != value.timestamps.cend(); ++stamp) {
        auto moment = *stamp ? instant(**stamp) : std::nullopt;
        if (!moment) {
            result.days.emplace_back("undated");
            if (timed)
                result.micros.emplace_back();
        } else {
            // Python astimezone must be representable both in UTC and in the
            // selected civil zone. Do not turn overflow into a fabricated date.
            if (*moment < minimum || *moment >= maximum)
                return {Code::out_of_range, result.days.size(), {}, {}};
            auto local = cctz::convert(floor<seconds>(*moment), zone);
            if (local.year() < 1 || local.year() > 9999)
                return {Code::out_of_range, result.days.size(), {}, {}};
            result.days.push_back(date_text(static_cast<int>(local.year()),
                                            static_cast<unsigned>(local.month()),
                                            static_cast<unsigned>(local.day())));
            if (timed)
                result.micros.emplace_back(moment->time_since_epoch().count());
        }
    }
    return result;
}
}
Receipt resolve(Query value) noexcept {
    auto result = resolve_impl(transfer::move(value), false);
    return {result.code, result.index, std::exchange(result.days, {})};
}
TimedReceipt resolve_timed(Query value) noexcept {
    return resolve_impl(transfer::move(value), true);
}
std::optional<Now> now() noexcept {
    auto moment = std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
    if (moment < std::chrono::sys_days(std::chrono::year{1970} / 1 / 1) || moment >= maximum)
        return {};
    auto day = std::chrono::floor<std::chrono::days>(moment);
    std::chrono::year_month_day date{day};
    auto time = std::chrono::hh_mm_ss(moment - day);
    auto result = date_text(static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
                            static_cast<unsigned>(date.day())) +
                  "T00:00:00";

    fill_digits(&result, 11, static_cast<unsigned>(time.hours().count()), 2);
    fill_digits(&result, 14, static_cast<unsigned>(time.minutes().count()), 2);
    fill_digits(&result, 17, static_cast<unsigned>(time.seconds().count()), 2);
    if (time.subseconds().count()) {
        result += ".000000";
        fill_digits(&result, 20, static_cast<unsigned>(time.subseconds().count()), 6);
    }
    result += "+00:00";
    return Now{
        transfer::move(result),
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(moment.time_since_epoch()).count())};
}

}
