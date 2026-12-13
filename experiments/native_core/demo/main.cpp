#include "pal_native/demo.hpp"

#include "demo_input.hpp"
#include "incarnation.hpp"
#include "observable_compare.hpp"
#include <exception>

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

    // Read-only comparison of an existing, completed private fixture run.
    // The strict differential command and its verdict remain unchanged.
    if (!arguments.empty() && arguments.front() == "observable") {
        if (arguments.size() != 4) {
            std::fprintf(
                stderr,
                "usage: pal-native-demo observable <script> <wire> <private-run-directory>\n");
            return kUsageExit;
        }
        std::string error;
        std::string const selection[] = {arguments[1] == "long_history" ? "measure"
                                                                        : "differential",
                                         arguments[1], arguments[2]};
        auto input = demo::parse_arguments(selection, error);
        if (!input) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return kUsageExit;
        }
        try {
            auto corpus = select_fixture(input->replay);
            auto root = std::filesystem::absolute(arguments[3]).lexically_normal();
            auto native = read_evidence(root / "native-evidence", corpus, EvidenceOrigin::native);
            auto reference =
                read_evidence(root / "reference-evidence", corpus, EvidenceOrigin::reference);
            auto result = demo::compare_observables(*native, *reference, corpus,
                                                    root / "native-root", root / "reference-root");
            std::printf("observable projection: %s\n", result.matched ? "MATCH" : "DIFFERENCE");
            for (auto const& d : result.differences)
                std::printf("difference: %s\n", d.c_str());
            if (result.truncated)
                std::printf("additional differences omitted from bounded report\n");
            std::printf(
                "scope: L1 message content/state at admission, close and restore; provider requests; tool calls/results; reply acceptance/content; delivery receipts; closure outcomes\n");
            std::printf(
                "not compared: routing identity (reference lacks original handle), turn archival metadata, live stream timing/presentation, internal trace, and workloads outside this fixture\n");
            return result.matched ? kMatchedExit : kDifferenceExit;
        } catch (std::exception const& e) {
            std::fprintf(stderr, "observable comparison unavailable: %s\n", e.what());
            return kDifferenceExit;
        }
    }

    std::string diagnostic;
    auto const parsed = demo::parse_arguments(arguments, diagnostic);
    if (!parsed) {
        std::fprintf(stderr, "pal-native-demo: %s\nusage: %s\n", diagnostic.c_str(),
                     std::string{demo::usage_line()}.c_str());
        return kUsageExit;
    }

    Report const report = run_demo(*parsed);
    std::printf("pal-native-demo %s %s %s: %s\n",
                std::string{demo::mode_name(parsed->mode)}.c_str(),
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
