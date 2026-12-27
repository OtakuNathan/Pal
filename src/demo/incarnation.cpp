#include "incarnation.hpp"

#include "demo_input.hpp"
#include "launch.hpp"
#include "plan_driver.hpp"
#include "run_plan.hpp"

#include "pal_native/python_edge.hpp"
#include "pal_native/resident.hpp"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pal::native_v1::demo {
namespace {

constexpr int kFailureExit = 1;
int fail(std::string const& message) {
    std::fprintf(stderr, "pal-native-demo %s: %s\n", std::string{kIncarnationCommand}.c_str(),
                 message.c_str());
    return kFailureExit;
}

} // namespace

int execute_incarnation(IncarnationConfig config) {
    std::string diagnostic;
    try {
        FixtureCorpus const corpus{ReplayInput{config.script, config.wire}, config.corpus_file,
                                   config.sha256};
        EdgeConfig const edge_config{corpus, config.root, config.evidence_dir, kEdgeCapacity};
        std::unique_ptr<PythonEdge> const edge = PythonEdge::open(edge_config);

        std::vector<UserInput> inputs;
        if (!load_fixture_inputs(corpus, inputs, diagnostic)) {
            return fail(diagnostic);
        }
        TraceForwarder forwarder{*edge};
        DriveOptions options;
        options.inputs = std::move(inputs);
        options.first_input = config.first_input;
        options.stop_marker = config.evidence_dir / std::string{kRestartMarkerName};
        options.stop_marker_content = config.sha256 + "\n";
        options.publish_stop_marker = config.stop;

        std::vector<PlanStep> const steps =
            config.stop ? plan_for(config.script) : continuation_plan();
        DriveOutcome outcome;
        Drain drain{};
        {
            auto created =
                Resident::create(kLimits, {edge->bind_effects(), forwarder.bind_observer()});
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
