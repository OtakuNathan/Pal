#include "test_support.hpp"

#include "demo_input.hpp"
#include "report.hpp"

#include <filesystem>
#include <string>
#include <system_error>

namespace {

using namespace pal::native_v1;
using namespace pal::native_v1::demo;

Report base_report() {
    Report report;
    report.directory = "/tmp/pal-native-demo-report-test";
    report.matched = true;
    return report;
}

RunSummary base_summary() {
    RunSummary summary;
    summary.input = DemoInput{RunMode::differential,
                              ReplayInput{Replay::ordinary, Wire::openai_completion}, kLimits};
    summary.native_evidence_dir = "/tmp/run/native-evidence";
    summary.reference_evidence_dir = "/tmp/run/reference-evidence";
    summary.corpus_file = "/fixtures/ordinary.json";
    summary.corpus_sha256 = std::string(64, 'a');
    summary.corpus_bytes = 4096;
    summary.fixture_inputs = 3;
    summary.checks = {"opened the native PythonEdge", "compared 12 evidence records"};
    summary.measurements = {
        {"native_path_wall", "ns", 1234u, "first ingress post to a joined Resident"},
        {"portal_crossing", "ns", std::nullopt, "not measurable from the driver"}};
    summary.lanes = {LaneRecordCount{"resident", 4, 4}};
    summary.commands = {"pal-native-demo differential ordinary openai_completion"};
    summary.out_of_scope = {"background handoff remains on the Python path"};
    return summary;
}

void renders_a_match_with_units_and_gaps() {
    Report const report = base_report();
    std::string const text = render_report(report, base_summary());

    demo_test::require_contains(text, "mode: differential", "the report names the mode");
    demo_test::require_contains(text, "script: ordinary", "the report names the script");
    demo_test::require_contains(text, "wire: openai_completion", "the report names the wire");
    demo_test::require_contains(text, "verdict: MATCH", "the report states the verdict");
    demo_test::require_contains(text, "corpus sha256: " + std::string(64, 'a'),
                                "the report records the verified corpus digest");
    demo_test::require_contains(text, "fixture ingress envelopes: 3",
                                "the report records the workload size");
    demo_test::require_contains(text, "opened the native PythonEdge", "every check is listed");
    demo_test::require_contains(text, "native_path_wall: 1234 ns",
                                "a measurement carries its unit");
    demo_test::require_contains(text, "portal_crossing: unavailable",
                                "an unmeasurable component is named, not invented");
    demo_test::require_contains(text, "resident: native 4, reference 4",
                                "per-lane record counts are reported");
    demo_test::require_contains(text, "pal-native-demo differential ordinary openai_completion",
                                "the reproduction command is included");
    demo_test::require_contains(text, "background handoff remains on the Python path",
                                "the out-of-scope list is included");
}

void renders_every_difference_and_unavailable_observation() {
    Report report = base_report();
    report.matched = false;
    report.differences = {"evidence: payload bytes differ at offset 7", "driver: gate not reached"};
    report.unavailable = {"idle_tree_pss: /proc counters unavailable"};
    std::string const text = render_report(report, base_summary());

    demo_test::require_contains(text, "verdict: DIFFERENCE", "a difference changes the verdict");
    demo_test::require_contains(text, "payload bytes differ at offset 7", "differences are listed");
    demo_test::require_contains(text, "driver: gate not reached", "every difference is listed");
    demo_test::require_contains(text, "idle_tree_pss: /proc counters unavailable",
                                "unavailable observations are listed");
}

void render_is_deterministic() {
    Report const report = base_report();
    RunSummary const summary = base_summary();
    demo_test::require_equal(render_report(report, summary), render_report(report, summary),
                             "the same run data renders the same report");
}

void writes_atomically_into_a_fresh_directory() {
    std::filesystem::path const root =
        std::filesystem::temp_directory_path() / "pal-native-demo-report-write-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::path const target = root / "nested" / "report.txt";

    std::string diagnostic;
    demo_test::require(write_file_atomic(target, "first\n", diagnostic),
                       "the report file is written: " + diagnostic);
    demo_test::require(std::filesystem::exists(target), "the report file exists");
    demo_test::require(!std::filesystem::exists(root / "nested" / "report.txt.tmp"),
                       "no partial temporary file is left behind");

    demo_test::require(write_file_atomic(target, "second\n", diagnostic),
                       "an existing report file is replaced");
    std::filesystem::remove_all(root, error);
}

} // namespace

int main() {
    renders_a_match_with_units_and_gaps();
    renders_every_difference_and_unavailable_observation();
    render_is_deterministic();
    writes_atomically_into_a_fresh_directory();
    return demo_test::finish();
}
