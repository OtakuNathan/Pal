#include "pal_native/demo.hpp"

#include "demo_input.hpp"
#include "evidence_compare.hpp"
#include "incarnation.hpp"
#include "memory_metrics.hpp"
#include "plan_driver.hpp"
#include "report.hpp"
#include "run_plan.hpp"
#include "supervisor.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <exception>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <unistd.h>

namespace pal::native_v1 {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
namespace demo = pal::native_v1::demo;

constexpr auto kStopGrace = 5s;
constexpr auto kWriterTimeout = 900s;
constexpr auto kQuietWindow = 250ms;
constexpr auto kQuietTimeout = 10s;
constexpr std::size_t kDiagnosticTail = 4096;
constexpr std::size_t kMaxReportDirectoryAttempts = 16;

// One fresh private experiment directory: mutable roots, evidence directories and the
// report are separate so neither writer can read the other's mutable state.
struct Layout {
    std::filesystem::path base;
    std::filesystem::path report_dir;
    std::filesystem::path native_root;
    std::filesystem::path reference_root;
    std::filesystem::path native_evidence;
    std::filesystem::path reference_evidence;
};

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

std::uint64_t to_nanoseconds(Clock::duration duration) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
}

std::string read_tail(std::filesystem::path const& file, std::size_t limit) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return {};
    }
    stream.seekg(0, std::ios::end);
    std::streamoff const size = stream.tellg();
    if (size <= 0) {
        return {};
    }
    std::streamoff const start =
        std::max<std::streamoff>(0, size - static_cast<std::streamoff>(limit));
    stream.seekg(start);
    std::string text(static_cast<std::size_t>(size - start), '\0');
    stream.read(text.data(), static_cast<std::streamsize>(text.size()));
    return text;
}

std::optional<std::filesystem::path> executable_path(std::string& diagnostic) {
    std::vector<char> buffer(4096, '\0');
    ssize_t const length = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (length <= 0) {
        diagnostic = "cannot resolve this executable through /proc/self/exe";
        return std::nullopt;
    }
    return std::filesystem::path{std::string{buffer.data(), static_cast<std::size_t>(length)}};
}

std::vector<std::string> incarnation_arguments(std::string_view phase, Layout const& layout,
                                               FixtureCorpus const& corpus, DemoInput const& input,
                                               std::size_t first_input) {
    return {std::string{demo::kIncarnationCommand},
            std::string{phase},
            layout.native_root.string(),
            layout.native_evidence.string(),
            corpus.file.string(),
            corpus.sha256,
            std::string{demo::script_name(input.replay.script)},
            std::string{demo::wire_name(input.replay.wire)},
            std::to_string(first_input)};
}

std::vector<std::string> out_of_scope_list() {
    return {
        "background handoff, compact, reset, /btw and model switch remain on the Python path",
        "full maintenance and control-plane workflows remain on the Python path",
        "PluginHost/discovery, proactive work and Bunshin workloads are not exercised",
        "no live settings, credentials, services, channels, production runtime root or deployment",
        "Jacquard generated-spec checks are structural evidence, not I/O correctness"};
}

// Observations the run makes: every entry is a check actually performed or a named
// gap, never a claim derived from a different run.
struct Verification {
    std::vector<std::string> checks;
    std::vector<std::string> differences;
    std::vector<std::string> unavailable;
    std::vector<demo::LaneRecordCount> lanes;

    void check(std::string text) {
        checks.push_back(std::move(text));
    }
    void difference(std::string text) {
        differences.push_back(std::move(text));
    }
    void unavailable_observation(std::string text) {
        unavailable.push_back(std::move(text));
    }
};

void fill_summary(demo::RunSummary& summary, DemoInput const& input, Layout const& layout,
                  FixtureCorpus const& corpus, std::size_t fixture_inputs) {
    summary.input = input;
    summary.corpus_file = corpus.file.string();
    summary.corpus_sha256 = corpus.sha256;
    summary.fixture_inputs = fixture_inputs;
    summary.native_evidence_dir = layout.native_evidence;
    summary.out_of_scope = out_of_scope_list();
    std::error_code error;
    summary.corpus_bytes = std::filesystem::file_size(corpus.file, error);
    if (error) {
        summary.corpus_bytes = 0;
    }
    summary.commands.push_back("pal-native-demo " + std::string{demo::mode_name(input.mode)} + " " +
                               std::string{demo::script_name(input.replay.script)} + " " +
                               std::string{demo::wire_name(input.replay.wire)});
    summary.commands.push_back("corpus " + corpus.file.string() + " sha256 " + corpus.sha256);
}

void count_lanes(EvidenceReader& reader, std::vector<demo::LaneRecordCount>& lanes) {
    std::vector<std::uint64_t> counts(demo::all_lanes().size(), 0);
    while (auto const record = reader.next()) {
        for (std::size_t index = 0; index < demo::all_lanes().size(); ++index) {
            if (demo::all_lanes()[index] == record->id.lane) {
                ++counts[index];
                break;
            }
        }
    }
    for (std::size_t index = 0; index < demo::all_lanes().size(); ++index) {
        lanes.push_back(demo::LaneRecordCount{
            std::string{demo::lane_name(demo::all_lanes()[index])}, counts[index], 0});
    }
}

// Reads both artifacts after their writers joined and compares them field for field.
// A single-origin run validates its own artifact instead of comparing.
void verify_artifacts(Verification& verification, Layout const& layout, FixtureCorpus const& corpus,
                      bool with_reference) {
    auto native_reader = read_evidence(layout.native_evidence, corpus, EvidenceOrigin::native);
    verification.check(
        "opened and validated the native v1 artifact, including lane continuity and causal links");
    if (!with_reference) {
        count_lanes(*native_reader, verification.lanes);
        return;
    }
    auto reference_reader =
        read_evidence(layout.reference_evidence, corpus, EvidenceOrigin::reference);
    verification.check(
        "opened and validated the reference v1 artifact, including lane continuity and causal links");
    demo::EvidenceComparison const comparison =
        demo::compare_evidence(*native_reader, *reference_reader, corpus);
    for (demo::LaneTally const& tally : comparison.lanes) {
        verification.lanes.push_back(demo::LaneRecordCount{std::string{demo::lane_name(tally.lane)},
                                                           tally.native_records,
                                                           tally.reference_records});
    }
    for (std::string const& difference : comparison.differences) {
        verification.difference("evidence: " + difference);
    }
    if (comparison.matched) {
        verification.check(
            "compared " + std::to_string(comparison.compared_records) +
            " evidence records field for field, including causes and exact payload bytes");
    }
}

void finalize(Report& report, Verification const& verification, demo::RunSummary summary) {
    report.matched = verification.differences.empty();
    report.differences = verification.differences;
    report.unavailable = verification.unavailable;
    summary.checks = verification.checks;
    summary.lanes = verification.lanes;
    std::string diagnostic;
    if (!demo::write_file_atomic(report.directory / "report.txt",
                                 demo::render_report(report, summary), diagnostic)) {
        report.matched = false;
        report.differences.push_back("cannot write the run report: " + diagnostic);
    }
}

Report run_single(DemoInput const& input, Layout const& layout, FixtureCorpus const& corpus,
                  std::vector<UserInput> const& inputs) {
    Report report;
    report.directory = layout.report_dir;
    demo::RunSummary summary;
    fill_summary(summary, input, layout, corpus, inputs.size());

    Verification verification;
    bool const measured = input.mode == RunMode::measure;
    std::unique_ptr<demo::ChildProcess> reference;
    std::optional<demo::TreeMemoryMonitor> monitor;

    try {
        EdgeConfig const native_config{corpus, layout.native_root, layout.native_evidence,
                                       demo::kEdgeCapacity};
        std::unique_ptr<PythonEdge> const edge = PythonEdge::open(native_config);
        verification.check(
            "opened the native PythonEdge on a fresh private root with the verified corpus");

        std::string diagnostic;
        if (input.mode != RunMode::native) {
            EdgeConfig const reference_config{corpus, layout.reference_root,
                                              layout.reference_evidence, demo::kEdgeCapacity};
            ReferenceLaunch const launch = reference_launch(reference_config);
            demo::LaunchSpec const spec{launch.executable, launch.arguments,
                                        layout.report_dir / "reference.stdout",
                                        layout.report_dir / "reference.stderr"};
            if (auto child = demo::ChildProcess::spawn(spec, diagnostic)) {
                reference = std::make_unique<demo::ChildProcess>(std::move(*child));
                summary.reference_evidence_dir = layout.reference_evidence;
                verification.check(
                    "spawned the production-Python reference adapter as a separate process");
            } else {
                verification.difference("the reference adapter could not be started: " +
                                        diagnostic);
            }
        }

        if (measured) {
            if (demo::wait_until_quiet(::getpid(), kQuietWindow, kQuietTimeout, diagnostic)) {
                demo::MemoryTotals idle;
                if (demo::sample_process_tree(::getpid(), idle, diagnostic)) {
                    summary.measurements.push_back(
                        {"idle_tree_pss", "bytes", idle.pss_bytes,
                         "whole isolated process tree at a quiet point before ingress, " +
                             std::to_string(idle.processes) + " processes"});
                    if (idle.unreadable != 0) {
                        verification.unavailable_observation(
                            "idle_tree_pss: " + std::to_string(idle.unreadable) +
                            " processes exposed no PSS counter");
                    }
                } else {
                    verification.unavailable_observation("idle_tree_pss: " + diagnostic);
                }
            } else {
                verification.unavailable_observation("idle_tree_pss: " + diagnostic);
            }
            monitor.emplace(::getpid(), 10ms);
            if (!monitor->start(diagnostic)) {
                verification.unavailable_observation("peak_tree_pss: " + diagnostic);
                monitor.reset();
            }
        }

        demo::DriveOptions options;
        options.inputs = inputs;
        demo::DriveOutcome outcome;
        Drain drain{};
        {
            demo::TraceForwarder forwarder{*edge};
            auto created = Resident::create(input.limits, *edge, forwarder);
            if (auto* failure = std::get_if<ResidentCreateFailure>(&created))
                throw std::runtime_error("resident initialization refused: " +
                                         std::to_string(static_cast<unsigned>(failure->code)));
            auto& resident = *std::get<std::unique_ptr<Resident>>(created);
            verification.check(
                "started Resident with finite capacities and forwarded every native Trace to the edge");
            auto const started = Clock::now();
            outcome = demo::drive(resident, *edge, forwarder, demo::plan_for(input.replay.script),
                                  options);
            drain = resident.stop_and_join();
            summary.measurements.push_back(
                {"native_path_wall", "ns", to_nanoseconds(Clock::now() - started),
                 "first ingress post to a joined Resident on the native path"});
        }
        verification.check("joined the Resident before closing the edge");
        summary.measurements.push_back({"native_dispatch_total", "ns", outcome.dispatch_ns,
                                        "every Resident::post call on the driver thread"});
        summary.measurements.push_back(
            {"portal_crossing", "ns", std::nullopt,
             "not measurable from the driver: the edge exposes no per-submit crossing counters"});
        verification.check("posted " + std::to_string(outcome.posted_inputs) +
                           " verified corpus envelopes as ingress");
        for (std::string const& failure : outcome.failures) {
            verification.difference("driver: " + failure);
        }

        EdgeClose const close = edge->close_and_join();
        verification.check("closed and joined the edge after the resident joined");
        for (auto const& fault : close.unresolved) {
            verification.difference("unresolved edge effect at shutdown: " + fault.diagnostic);
        }

        bool const residue = !drain.unresolved.empty() || drain.terminal_close.has_value();
        if (drain.clean == residue) {
            verification.difference(
                "the drain reported clean=" + std::string{drain.clean ? "true" : "false"} +
                " while its unresolved/terminal residue says otherwise");
        } else if (drain.terminal_close) {
            verification.check(
                "session ended with an unconfirmed close reported under its original ticket");
        } else {
            verification.check("the drain settled with a consistent residue report");
        }

        if (reference) {
            auto const status = reference->wait(kWriterTimeout);
            if (!status) {
                verification.difference(
                    "the reference adapter did not exit within the observed timeout");
                reference->terminate(kStopGrace);
            } else if (!status->exited) {
                verification.difference("the reference adapter was terminated by signal " +
                                        std::to_string(status->signal));
            } else if (status->code != 0) {
                verification.difference(
                    "the reference adapter exited with code " + std::to_string(status->code) +
                    ": " + read_tail(layout.report_dir / "reference.stderr", kDiagnosticTail));
            } else {
                verification.check("the reference adapter exited zero");
            }
        }

        if (monitor) {
            demo::MemoryTotals peak;
            if (monitor->stop(peak, diagnostic)) {
                summary.measurements.push_back({"peak_tree_pss", "bytes", peak.pss_bytes,
                                                "largest whole-tree sample during the run, " +
                                                    std::to_string(peak.processes) + " processes"});
                if (peak.unreadable != 0) {
                    verification.unavailable_observation(
                        "peak_tree_pss: " + std::to_string(peak.unreadable) +
                        " processes exposed no PSS counter");
                }
            } else {
                verification.unavailable_observation("peak_tree_pss: " + diagnostic);
            }
            monitor.reset();
        }

        verify_artifacts(verification, layout, corpus, input.mode != RunMode::native);
    } catch (std::exception const& failure) {
        verification.difference(std::string{"the isolated run failed: "} + failure.what());
    }

    finalize(report, verification, std::move(summary));
    return report;
}

Report run_restart(DemoInput const& input, Layout const& layout, FixtureCorpus const& corpus,
                   std::vector<UserInput> const& inputs) {
    Report report;
    report.directory = layout.report_dir;
    demo::RunSummary summary;
    fill_summary(summary, input, layout, corpus, inputs.size());
    summary.reference_evidence_dir = layout.reference_evidence;

    Verification verification;
    std::string diagnostic;
    std::string const marker_content = corpus.sha256 + "\n";
    std::optional<demo::ChildProcess> native_writer;
    std::optional<demo::ChildProcess> reference_writer;

    try {
        auto const self = executable_path(diagnostic);
        if (!self) {
            verification.difference("cannot supervise a native writer incarnation: " + diagnostic);
        } else {
            demo::LaunchSpec const spec{
                *self, incarnation_arguments(demo::kStopPhase, layout, corpus, input, 0),
                layout.report_dir / "native-1.stdout", layout.report_dir / "native-1.stderr"};
            if (auto child = demo::ChildProcess::spawn(spec, diagnostic)) {
                native_writer.emplace(std::move(*child));
                verification.check(
                    "spawned the first native writer incarnation as a supervised process");
            } else {
                verification.difference("the first native incarnation could not be started: " +
                                        diagnostic);
            }
        }

        EdgeConfig const reference_config{corpus, layout.reference_root, layout.reference_evidence,
                                          demo::kEdgeCapacity};
        ReferenceLaunch const launch = reference_launch(reference_config);
        demo::LaunchSpec const first_reference{launch.executable, launch.arguments,
                                               layout.report_dir / "reference-1.stdout",
                                               layout.report_dir / "reference-1.stderr"};
        if (auto child = demo::ChildProcess::spawn(first_reference, diagnostic)) {
            reference_writer.emplace(std::move(*child));
            verification.check(
                "spawned the production-Python reference writer as a separate process");
        } else {
            verification.difference("the reference writer could not be started: " + diagnostic);
        }

        auto const require_marker = [&](std::filesystem::path const& directory,
                                        std::string_view side) {
            if (!demo::wait_for_file(directory / std::string{demo::kRestartMarkerName},
                                     marker_content, kWriterTimeout, diagnostic)) {
                verification.difference(
                    std::string{side} +
                    " writer never published its restart marker: " + diagnostic);
                return false;
            }
            return true;
        };
        if (!native_writer || !reference_writer) {
            throw std::runtime_error("both first writers must start before a restart cut");
        }
        if (!require_marker(layout.native_evidence, "the native") ||
            !require_marker(layout.reference_evidence, "the reference")) {
            throw std::runtime_error("refusing a successor without two observed restart cuts");
        }
        verification.check(
            "both writers published restart-ready.v1 for the verified corpus digest");

        auto const stop_writer = [&](std::optional<demo::ChildProcess>& writer,
                                     std::string_view side) {
            auto const status = writer->crash_and_wait();
            if (!status || !writer->reaped() || status->exited || status->signal != SIGKILL) {
                verification.difference(
                    std::string{side} +
                    " writer process death at the durable cut was not confirmed");
                return false;
            }
            verification.check(std::string{side} +
                               " writer was killed and reaped at its durable point");
            writer.reset();
            return true;
        };
        bool const native_stopped = stop_writer(native_writer, "the native");
        bool const reference_stopped = stop_writer(reference_writer, "the reference");
        if (!native_stopped || !reference_stopped) {
            throw std::runtime_error("refusing a successor without confirming both writer deaths");
        }
        verification.check("reaped every stopped writer before opening a successor");

        if (self) {
            demo::LaunchSpec const spec{
                *self,
                incarnation_arguments(demo::kRestorePhase, layout, corpus, input, inputs.size()),
                layout.report_dir / "native-2.stdout", layout.report_dir / "native-2.stderr"};
            if (auto child = demo::ChildProcess::spawn(spec, diagnostic)) {
                demo::ExitStatus const status =
                    child->wait(kWriterTimeout).value_or(child->terminate(kStopGrace));
                if (!status.exited || status.code != 0) {
                    verification.difference(
                        "the restored native writer did not close cleanly: " +
                        std::string{status.exited ? "code " + std::to_string(status.code)
                                                  : "signal " + std::to_string(status.signal)} +
                        " " + read_tail(layout.report_dir / "native-2.stderr", kDiagnosticTail));
                } else {
                    verification.check(
                        "the restored native writer reopened the same private point and wrote a full point without generating");
                }
            } else {
                verification.difference("the restored native incarnation could not be started: " +
                                        diagnostic);
            }
        }

        demo::LaunchSpec const second_reference{launch.executable, launch.arguments,
                                                layout.report_dir / "reference-2.stdout",
                                                layout.report_dir / "reference-2.stderr"};
        if (auto child = demo::ChildProcess::spawn(second_reference, diagnostic)) {
            demo::ExitStatus const status =
                child->wait(kWriterTimeout).value_or(child->terminate(kStopGrace));
            if (!status.exited || status.code != 0) {
                verification.difference(
                    "the restored reference writer did not exit cleanly: " +
                    std::string{status.exited ? "code " + std::to_string(status.code)
                                              : "signal " + std::to_string(status.signal)} +
                    " " + read_tail(layout.report_dir / "reference-2.stderr", kDiagnosticTail));
            } else {
                verification.check("the restored reference writer exited zero");
            }
        } else {
            verification.difference("the restored reference writer could not be started: " +
                                    diagnostic);
        }

        verify_artifacts(verification, layout, corpus, true);
    } catch (std::exception const& failure) {
        verification.difference(std::string{"the restart run failed: "} + failure.what());
    }

    finalize(report, verification, std::move(summary));
    return report;
}

} // namespace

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
    auto const layout = create_layout(diagnostic);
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

    std::vector<UserInput> inputs;
    if (!demo::load_fixture_inputs(corpus, inputs, diagnostic)) {
        report.differences.push_back(diagnostic);
        return report;
    }

    return input.replay.script == Replay::restart ? run_restart(input, *layout, corpus, inputs)
                                                  : run_single(input, *layout, corpus, inputs);
}

} // namespace pal::native_v1
