#include "pal_native/archive_calendar.hpp"
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <string_view>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive calendar driver must be exception-disabled
#endif
using namespace pal::native_v1::persistence::archive_calendar;
void check(bool value, std::source_location where = std::source_location::current()) {
    if (!value) {
        std::cerr << "archive calendar contract failed at line " << where.line() << '\n';
        std::abort();
    }
}
int main(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "--timed") {
        if (argc < 3)
            return 2;
        Query query{argv[2], {}};
        for (int i = 3; i < argc; ++i)
            query.timestamps.emplace_back(std::string(argv[i]));
        auto result = resolve_timed(std::move(query));
        if (result.code != Code::ok) {
            std::cout << "!" << static_cast<int>(result.code) << ':' << result.index << '\n';
            return 0;
        }
        for (std::size_t i = 0; i < result.days.size(); ++i) {
            std::cout << result.days[i] << '\t';
            if (result.micros[i])
                std::cout << *result.micros[i];
            else
                std::cout << '-';
            std::cout << '\n';
        }
        return 0;
    }
    if (argc > 1) {
        Query query{argv[1], {}};
        for (int i = 2; i < argc; ++i)
            query.timestamps.emplace_back(std::string(argv[i]));
        auto result = resolve(std::move(query));
        if (result.code != Code::ok) {
            std::cout << "!" << static_cast<int>(result.code) << ':' << result.index << '\n';
            return 0;
        }
        for (auto const& day : result.days)
            std::cout << day << '\n';
        return 0;
    }
    auto utc = resolve({"UTC",
                        {"2020-01-01T00:00:00+01:00", "2020-01-01T09:00:00+08:00",
                         "2020-01-01T00:00:00.000001+00:00:01.1", "2020-W01-3T12Z",
                         "20200101T1230Z", "2020-01-01T12:00", std::nullopt, "no timestamp"}});
    check(utc.code == Code::ok &&
          utc.days == std::vector<std::string>{"2019-12-31", "2020-01-01", "2019-12-31",
                                               "2020-01-01", "2020-01-01", "undated", "undated",
                                               "undated"});
    auto ny = resolve({"America/New_York",
                       {"2024-07-01T04:00:00Z", "2024-07-01T03:59:59Z", "2024-01-01T04:59:59Z"}});
    check(ny.code == Code::ok &&
          ny.days == std::vector<std::string>{"2024-07-01", "2024-06-30", "2023-12-31"});
    check(resolve({"No/Such/Zone", {"2024-01-01T00:00:00Z"}}).code == Code::invalid_zone);
    check(resolve({"../UTC", {"2024-01-01T00:00:00Z"}}).code == Code::invalid_zone);
    check(resolve({"UTC", {"0001-01-01T00:00:00+01:00"}}).code == Code::out_of_range);
    auto time = now();
    check(time.has_value() && time->epoch_seconds > 0);
    auto today = resolve({"UTC", {time->recorded_at}});
    check(today.code == Code::ok && today.days.front() == time->recorded_at.substr(0, 10));
    return 0;
}
