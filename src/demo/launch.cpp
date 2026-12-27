#include "launch.hpp"
#include "demo_input.hpp"
#include "incarnation.hpp"
#include <cctype>
#include <cstdio>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <unistd.h>

namespace pal::native_v1 {
namespace {
using demo::Layout;
constexpr std::size_t kMaxReportDirectoryAttempts = 16;

std::optional<Layout> create_layout(std::string& diagnostic) {
    std::error_code error;
    std::filesystem::path const parent = std::filesystem::temp_directory_path(error);
    if (error) {
        diagnostic = "cannot resolve a private temporary directory: " + error.message();
        return std::nullopt;
    }
    for (std::size_t attempt = 0; attempt < kMaxReportDirectoryAttempts; ++attempt) {
        std::filesystem::path const base =
            parent /
            ("pal-native-demo-" + std::to_string(::getpid()) + "-" + std::to_string(attempt));
        if (std::filesystem::exists(base, error)) {
            continue;
        }
        Layout layout;
        layout.base = base;
        layout.report_dir = base / "report";
        layout.native_root = base / "native-root";
        layout.reference_root = base / "reference-root";
        layout.native_evidence = base / "native-evidence";
        layout.reference_evidence = base / "reference-evidence";
        bool created = true;
        for (auto const& path : {layout.report_dir, layout.native_root, layout.reference_root,
                                 layout.native_evidence, layout.reference_evidence}) {
            std::filesystem::create_directories(path, error);
            if (error) {
                created = false;
                break;
            }
        }
        if (created) {
            diagnostic.clear();
            return layout;
        }
    }
    diagnostic = "cannot create a fresh private experiment directory under " + parent.string();
    return std::nullopt;
}

}

Report run_demo(DemoInput const& input) {
    Report report;
    if (!demo::selection_supported(input.mode, input.replay.script) ||
        input.limits.queued_users == 0 || input.limits.queued_events == 0 ||
        input.limits.outstanding_effects == 0) {
        report.differences.push_back(
            "invalid selection: the mode, script or capacities cannot start an isolated run");
        return report;
    }

    std::string diagnostic;
    auto layout = create_layout(diagnostic);
    if (!layout) {
        report.differences.push_back(diagnostic);
        return report;
    }
    report.directory = layout->report_dir;

    FixtureCorpus corpus;
    try {
        corpus = select_fixture(input.replay);
    } catch (std::exception const& failure) {
        report.differences.push_back(std::string{"cannot select the fixture corpus: "} +
                                     failure.what());
        return report;
    }
    if (corpus.file.empty() || !std::filesystem::exists(corpus.file)) {
        report.differences.push_back("missing pinned fixture corpus at '" + corpus.file.string() +
                                     "': an input blocker, not permission to substitute a fixture");
        return report;
    }
    if (corpus.sha256.size() != 64) {
        report.differences.push_back(
            "the selected corpus digest is not a SHA-256 hex digest: the corpus cannot be verified");
        return report;
    }

    return demo::execute_demo(input, std::move(*layout), std::move(corpus));
}

namespace demo {
namespace {
constexpr int kUsageExit = 2;
constexpr std::size_t kIncarnationArguments = 8;

bool is_sha256_hex(std::string const& value) {
    if (value.size() != 64) {
        return false;
    }
    for (char const character : value) {
        if (!std::isxdigit(static_cast<unsigned char>(character)) ||
            std::isupper(static_cast<unsigned char>(character))) {
            return false;
        }
    }
    return true;
}

std::optional<IncarnationConfig> parse(std::span<std::string const> arguments,
                                       std::string& diagnostic) {
    if (arguments.size() != kIncarnationArguments) {
        diagnostic = "the incarnation protocol expects " + std::to_string(kIncarnationArguments) +
                     " arguments, received " + std::to_string(arguments.size());
        return std::nullopt;
    }
    IncarnationConfig config;
    if (arguments[0] == kStopPhase) {
        config.stop = true;
    } else if (arguments[0] == kRestorePhase) {
        config.stop = false;
    } else {
        diagnostic = "unknown incarnation phase '" + arguments[0] + "'";
        return std::nullopt;
    }
    config.root = arguments[1];
    config.evidence_dir = arguments[2];
    config.corpus_file = arguments[3];
    config.sha256 = arguments[4];
    if (!is_sha256_hex(config.sha256)) {
        diagnostic = "the incarnation corpus digest is not lowercase SHA-256 hex";
        return std::nullopt;
    }
    // A private incarnation belongs to the differential restart, not the public
    // single-writer mode (which correctly rejects restart).
    std::string const names[] = {"differential", arguments[5], arguments[6]};
    auto const selection = parse_arguments(std::span<std::string const>{names, 3}, diagnostic);
    if (!selection) {
        return std::nullopt;
    }
    config.script = selection->replay.script;
    config.wire = selection->replay.wire;
    try {
        std::size_t consumed = 0;
        config.first_input = static_cast<std::size_t>(std::stoull(arguments[7], &consumed));
        if (consumed != arguments[7].size()) {
            throw std::invalid_argument{"trailing characters"};
        }
    } catch (std::exception const&) {
        diagnostic = "the incarnation first input index is not a number";
        return std::nullopt;
    }
    return config;
}

}
int run_incarnation(std::span<std::string const> arguments) {
    std::string diagnostic;
    auto config = parse(arguments, diagnostic);
    if (!config) {
        std::fprintf(stderr, "pal-native-demo %s: %s\n", std::string{kIncarnationCommand}.c_str(),
                     diagnostic.c_str());
        return kUsageExit;
    }
    if (config->script != Replay::restart) {
        std::fprintf(
            stderr,
            "pal-native-demo %s: the private incarnation protocol only runs the restart script\n",
            std::string{kIncarnationCommand}.c_str());
        return 1;
    }
    return execute_incarnation(std::move(*config));
}
}
}
