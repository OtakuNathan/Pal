#include "incarnation.hpp"

#include "demo_input.hpp"
#include "plan_driver.hpp"
#include "run_plan.hpp"

#include "pal_native/python_edge.hpp"
#include "pal_native/resident.hpp"

#include <cctype>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pal::native_v1::demo {
namespace {

constexpr int kFailureExit = 1;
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

struct IncarnationConfig {
    bool stop{false};
    std::filesystem::path root;
    std::filesystem::path evidence_dir;
    std::filesystem::path corpus_file;
    std::string sha256;
    Replay script{Replay::restart};
    Wire wire{Wire::openai_completion};
    std::size_t first_input{0};
};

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

int fail(std::string const& message) {
    std::fprintf(stderr, "pal-native-demo %s: %s\n", std::string{kIncarnationCommand}.c_str(),
                 message.c_str());
    return kFailureExit;
}

} // namespace

int run_incarnation(std::span<std::string const> arguments) {
    std::string diagnostic;
    auto const config = parse(arguments, diagnostic);
    if (!config) {
        std::fprintf(stderr, "pal-native-demo %s: %s\n", std::string{kIncarnationCommand}.c_str(),
                     diagnostic.c_str());
        return kUsageExit;
    }
    if (config->script != Replay::restart) {
        return fail("the private incarnation protocol only runs the restart script");
    }
    try {
        FixtureCorpus const corpus{ReplayInput{config->script, config->wire}, config->corpus_file,
                                   config->sha256};
        EdgeConfig const edge_config{corpus, config->root, config->evidence_dir, kEdgeCapacity};
        std::unique_ptr<PythonEdge> const edge = PythonEdge::open(edge_config);

        std::vector<UserInput> inputs;
        if (!load_fixture_inputs(corpus, inputs, diagnostic)) {
            return fail(diagnostic);
        }
        TraceForwarder forwarder{*edge};
        DriveOptions options;
        options.inputs = std::move(inputs);
        options.first_input = config->first_input;
        options.stop_marker = config->evidence_dir / std::string{kRestartMarkerName};
        options.stop_marker_content = config->sha256 + "\n";
        options.publish_stop_marker = config->stop;

        std::vector<PlanStep> const steps =
            config->stop ? plan_for(config->script) : continuation_plan();
        DriveOutcome outcome;
        Drain drain{};
        {
            auto created = Resident::create(kLimits, *edge, forwarder);
            if (auto* failure = std::get_if<ResidentCreateFailure>(&created))
                return fail("resident startup refused with code " +
                            std::to_string(static_cast<unsigned>(failure->code)) + ", system " +
                            std::to_string(failure->system));
            auto resident = std::get<std::unique_ptr<Resident>>(std::move(created));
            outcome = drive(*resident, *edge, forwarder, steps, options);
            drain = resident->stop_and_join();
        }
        EdgeClose const close = edge->close_and_join();

        for (std::string const& failure : outcome.failures) {
            std::fprintf(stderr, "pal-native-demo %s: %s\n",
                         std::string{kIncarnationCommand}.c_str(), failure.c_str());
        }
        if (!outcome.ok()) {
            return kFailureExit;
        }
        if (!drain.clean || !drain.unresolved.empty() || drain.terminal_close.has_value()) {
            return fail("the restored writer did not settle without unresolved residue");
        }
        if (!close.unresolved.empty()) {
            return fail("the restored writer reported unresolved effects at shutdown");
        }
        if (close.checkpoint != Persistence::saved) {
            return fail("the restored writer did not write a full point on clean shutdown");
        }
        return 0;
    } catch (std::exception const& failure) {
        return fail(std::string{"writer incarnation failed: "} + failure.what());
    }
}

} // namespace pal::native_v1::demo
