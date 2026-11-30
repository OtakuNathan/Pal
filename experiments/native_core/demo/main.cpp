#include "pal_native/demo.hpp"

#include "demo_input.hpp"
#include "incarnation.hpp"

#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace {

constexpr int kMatchedExit = 0;
constexpr int kDifferenceExit = 1;
constexpr int kUsageExit = 2;

} // namespace

int main(int argc, char** argv) {
    using namespace pal::native_v1;

    std::vector<std::string> arguments;
    if (argc > 1) {
        arguments.reserve(static_cast<std::size_t>(argc - 1));
        for (int index = 1; index < argc; ++index) {
            arguments.emplace_back(argv[index] == nullptr ? "" : argv[index]);
        }
    }

    // Private process protocol for the restart script only; never a user mode.
    if (!arguments.empty() && arguments.front() == demo::kIncarnationCommand) {
        return demo::run_incarnation(
            std::span<std::string const>{arguments.data() + 1, arguments.size() - 1});
    }

    std::string diagnostic;
    auto const parsed = demo::parse_arguments(arguments, diagnostic);
    if (!parsed) {
        std::fprintf(stderr, "pal-native-demo: %s\nusage: %s\n", diagnostic.c_str(),
            std::string{demo::usage_line()}.c_str());
        return kUsageExit;
    }

    Report const report = run_demo(*parsed);
    std::printf("pal-native-demo %s %s %s: %s\n", std::string{demo::mode_name(parsed->mode)}.c_str(),
        std::string{demo::script_name(parsed->replay.script)}.c_str(),
        std::string{demo::wire_name(parsed->replay.wire)}.c_str(),
        report.matched ? "MATCH" : "DIFFERENCE");
    if (!report.directory.empty()) {
        std::printf("report: %s\n", (report.directory / "report.txt").string().c_str());
    }
    for (std::string const& difference : report.differences) {
        std::printf("difference: %s\n", difference.c_str());
    }
    for (std::string const& unavailable : report.unavailable) {
        std::printf("unavailable: %s\n", unavailable.c_str());
    }
    return report.matched ? kMatchedExit : kDifferenceExit;
}
