#include "test_support.hpp"

#include "demo_input.hpp"

#include <string>
#include <vector>

namespace {

using namespace pal::native_v1;
using namespace pal::native_v1::demo;

std::optional<DemoInput> parse(std::vector<std::string> arguments, std::string& diagnostic) {
    return parse_arguments(std::span<std::string const>{arguments.data(), arguments.size()},
                           diagnostic);
}

void parses_the_declared_shapes() {
    std::string diagnostic;
    auto const ordinary = parse({"differential", "ordinary", "openai_completion"}, diagnostic);
    demo_test::require(ordinary.has_value(), "differential ordinary openai_completion parses");
    if (ordinary) {
        demo_test::require(ordinary->mode == RunMode::differential, "mode is differential");
        demo_test::require(ordinary->replay.script == Replay::ordinary, "script is ordinary");
        demo_test::require(ordinary->replay.wire == Wire::openai_completion,
                           "wire is openai_completion");
        demo_test::require(ordinary->limits.queued_users == kQueuedUsers, "user capacity is fixed");
        demo_test::require(ordinary->limits.queued_events == kQueuedEvents,
                           "event capacity is fixed");
        demo_test::require(ordinary->limits.outstanding_effects == kOutstandingEffects,
                           "effect capacity is fixed");
    }

    auto const measured = parse({"measure", "long_history", "anthropic_messages"}, diagnostic);
    demo_test::require(measured.has_value(), "measure long_history anthropic_messages parses");
    if (measured) {
        demo_test::require(measured->mode == RunMode::measure, "mode is measure");
        demo_test::require(measured->replay.script == Replay::long_history,
                           "script is long_history");
        demo_test::require(measured->replay.wire == Wire::anthropic_messages,
                           "wire is anthropic_messages");
    }
}

void rejects_illegal_input_before_any_state() {
    std::string diagnostic;
    demo_test::require(!parse({}, diagnostic), "no arguments is rejected");
    demo_test::require(!diagnostic.empty(), "missing arguments explains itself");
    demo_test::require(!parse({"native", "ordinary"}, diagnostic), "two arguments is rejected");
    demo_test::require(!parse({"native", "ordinary", "openai_completion", "extra"}, diagnostic),
                       "four arguments is rejected");
    demo_test::require(!parse({"live", "ordinary", "openai_completion"}, diagnostic),
                       "unknown mode is rejected");
    demo_test::require(!parse({"native", "live", "openai_completion"}, diagnostic),
                       "unknown script is rejected");
    demo_test::require(!parse({"native", "ordinary", "live"}, diagnostic),
                       "unknown wire is rejected");
    demo_test::require(!parse({"measure", "ordinary", "openai_completion"}, diagnostic),
                       "measure runs only the long fixture");
    demo_test::require(!parse({"differential", "long_history", "openai_completion"}, diagnostic),
                       "the long fixture is not compared by differential");
    demo_test::require(!parse({"native", "restart", "openai_completion"}, diagnostic),
                       "a single native writer cannot run the restart program");
    demo_test::require_contains(diagnostic, "restart", "the rejection names the script");
}

void every_name_round_trips() {
    Replay const scripts[] = {
        Replay::ordinary,           Replay::priority_and_barriers, Replay::stale_teardown,
        Replay::stop_before_accept, Replay::stop_after_accept,     Replay::restart,
        Replay::revoked_tool,       Replay::outbox_rejection,      Replay::remote_failure,
        Replay::transport_loss,     Replay::long_history};
    for (Replay const script : scripts) {
        std::string const name{script_name(script)};
        demo_test::require(name != "unknown", "every script has a declared spelling: " + name);
        RunMode const mode =
            script == Replay::long_history ? RunMode::measure : RunMode::differential;
        std::string diagnostic;
        auto const parsed =
            parse({std::string{mode_name(mode)}, name, "anthropic_messages"}, diagnostic);
        demo_test::require(parsed.has_value(), "script spelling re-parses: " + name);
        if (parsed) {
            demo_test::require(parsed->replay.script == script, "script round-trips: " + name);
        }
    }
    Wire const wires[] = {Wire::openai_completion, Wire::anthropic_messages};
    for (Wire const wire : wires) {
        std::string const name{wire_name(wire)};
        std::string diagnostic;
        auto const parsed = parse({"native", "ordinary", name}, diagnostic);
        demo_test::require(parsed.has_value(), "wire spelling re-parses: " + name);
        if (parsed) {
            demo_test::require(parsed->replay.wire == wire, "wire round-trips: " + name);
        }
    }
    RunMode const modes[] = {RunMode::native, RunMode::differential, RunMode::measure};
    for (RunMode const mode : modes) {
        demo_test::require(mode_name(mode) != "unknown", "every mode has a declared spelling");
    }
    demo_test::require_contains(std::string{usage_line()}, "pal-native-demo",
                                "usage names the CLI");
}

} // namespace

int main() {
    parses_the_declared_shapes();
    rejects_illegal_input_before_any_state();
    every_name_round_trips();
    return demo_test::finish();
}
