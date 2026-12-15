#include "test_support.hpp"

#include "supervisor.hpp"

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace {

using namespace pal::native_v1::demo;
using namespace std::chrono_literals;

std::filesystem::path scratch_root() {
    return std::filesystem::temp_directory_path() / "pal-native-demo-supervisor-test";
}

void a_finished_child_reports_its_exit_code() {
    std::string diagnostic;
    auto child = ChildProcess::spawn(LaunchSpec{"/bin/sh", {"-c", "exit 0"}, {}, {}}, diagnostic);
    demo_test::require(child.has_value(), "a literal executable path spawns: " + diagnostic);
    if (!child) {
        return;
    }
    auto const status = child->wait(10s);
    demo_test::require(status.has_value(), "the child is reaped within the bound");
    if (status) {
        demo_test::require(status->exited, "a normal exit is not a signal");
        demo_test::require(status->code == 0, "the exit code is preserved");
    }
    demo_test::require(child->reaped(), "the child is reaped exactly once");
}

void long_argument_lists_arrive_intact() {
    std::string diagnostic;
    LaunchSpec spec{"/bin/sh",
                    {"-c", "test \"$#\" = 64 && test \"$1\" = first && test \"${64}\" = last",
                     "fixture", "first"},
                    {},
                    {}};
    spec.arguments.insert(spec.arguments.end(), 62, "middle");
    spec.arguments.push_back("last");
    auto child = ChildProcess::spawn(std::move(spec), diagnostic);
    demo_test::require(child.has_value(), "long argv spawns: " + diagnostic);
    if (!child)
        return;
    auto status = child->wait(10s);
    demo_test::require(status && status->exited && status->code == 0,
                       "long argv reaches child without truncation");
}

void invalid_launch_is_not_silently_accepted() {
    std::string diagnostic;
    auto invalid =
        ChildProcess::spawn(LaunchSpec{"/bin/true", {std::string("x\0y", 3)}, {}, {}}, diagnostic);
    demo_test::require(!invalid && !diagnostic.empty(),
                       "an embedded NUL cannot truncate an argument");
    auto child =
        ChildProcess::spawn(LaunchSpec{"/bin/true", {}, "/dev/null/invalid", {}}, diagnostic);
    demo_test::require(child.has_value(), "the redirect failure is observable");
    if (!child)
        return;
    auto status = child->wait(10s);
    demo_test::require(status && status->exited && status->code == 126,
                       "failed redirection stops the child before exec");
}

void a_nonzero_exit_is_visible() {
    std::string diagnostic;
    auto child = ChildProcess::spawn(LaunchSpec{"/bin/sh", {"-c", "exit 1"}, {}, {}}, diagnostic);
    demo_test::require(child.has_value(), "the failing child spawns");
    if (!child) {
        return;
    }
    auto const status = child->wait(10s);
    demo_test::require(status.has_value() && status->exited && status->code == 1,
                       "a nonzero exit code is preserved");
}

void an_unexecutable_path_fails_visibly(std::size_t arguments) {
    std::string diagnostic;
    auto child = ChildProcess::spawn(LaunchSpec{"/nonexistent/pal-native-binary",
                                                std::vector<std::string>(arguments, "fixture"),
                                                {},
                                                {}},
                                     diagnostic);
    demo_test::require(child.has_value(), "the fork succeeds so the failure is observable");
    if (!child) {
        return;
    }
    auto const status = child->wait(10s);
    demo_test::require(status.has_value() && status->exited && status->code == 127,
                       "an exec failure exits 127 instead of looking like success");
}

void termination_stops_a_running_writer_without_waiting_for_it() {
    std::string diagnostic;
    auto child = ChildProcess::spawn(LaunchSpec{"/bin/sleep", {"5"}, {}, {}}, diagnostic);
    demo_test::require(child.has_value(), "a long running child spawns");
    if (!child) {
        return;
    }
    demo_test::require(!child->wait(50ms).has_value(),
                       "a bounded wait expires while it still runs");
    ExitStatus const status = child->terminate(2s);
    demo_test::require(!status.exited, "termination is a signal, never a clean exit code");
    demo_test::require(status.signal == SIGTERM || status.signal == SIGKILL,
                       "the writer was signalled at its durable point");
    demo_test::require(child->reaped(), "the terminated child is reaped");
}

void markers_are_polled_by_exact_content() {
    std::error_code error;
    std::filesystem::path const root = scratch_root();
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root, error);
    std::filesystem::path const marker = root / "restart-ready.v1";
    std::string const expected = std::string(64, 'a') + "\n";

    std::string diagnostic;
    demo_test::require(!wait_for_file(marker, expected, 50ms, diagnostic),
                       "an absent marker times out");
    demo_test::require_contains(diagnostic, "restart-ready.v1", "the timeout names the marker");

    {
        std::ofstream stream(marker, std::ios::binary | std::ios::trunc);
        stream << "different\n";
    }
    demo_test::require(!wait_for_file(marker, expected, 50ms, diagnostic),
                       "a marker with other bytes does not count");

    {
        std::ofstream stream(marker, std::ios::binary | std::ios::trunc);
        stream << expected;
    }
    demo_test::require(wait_for_file(marker, expected, 50ms, diagnostic),
                       "the exact marker content is accepted: " + diagnostic);
    std::filesystem::remove_all(root, error);
}

} // namespace

int main() {
    a_finished_child_reports_its_exit_code();
    a_nonzero_exit_is_visible();
    invalid_launch_is_not_silently_accepted();
    long_argument_lists_arrive_intact();
    an_unexecutable_path_fails_visibly(0);
    an_unexecutable_path_fails_visibly(64);
    termination_stops_a_running_writer_without_waiting_for_it();
    markers_are_polled_by_exact_content();
    return demo_test::finish();
}
