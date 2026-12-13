#include "test_support.hpp"

#include "memory_metrics.hpp"
#include "supervisor.hpp"

#include <chrono>
#include <thread>

#include <unistd.h>

namespace {

using namespace pal::native_v1::demo;
using namespace std::chrono_literals;

#if defined(__linux__)
void the_owning_tree_is_accounted_for() {
    MemoryTotals totals;
    std::string diagnostic;
    demo_test::require(sample_process_tree(::getpid(), totals, diagnostic),
                       "the current process tree is sampleable: " + diagnostic);
    demo_test::require(totals.processes >= 1, "the root process contributes to the tree");
    demo_test::require(totals.rss_bytes > 0, "resident memory is accounted for");
    demo_test::require(totals.pss_bytes > 0, "PSS is accounted for, not silently zero");
    demo_test::require(totals.unreadable == 0, "every contributing process exposed its counters");
}

void a_missing_root_is_not_an_empty_sample() {
    MemoryTotals totals;
    std::string diagnostic;
    demo_test::require(!sample_process_tree(-1, totals, diagnostic),
                       "an invalid root is a diagnostic, not zero usage");
    demo_test::require(!diagnostic.empty(), "the failure names itself");
}

void a_quiet_tree_settles() {
    std::string diagnostic;
    // Sampling /proc consumes CPU and must not count toward the target's ticks.
    auto child = ChildProcess::spawn(LaunchSpec{"/bin/sleep", {"10"}, {}, {}}, diagnostic);
    demo_test::require(child.has_value(), "quiet child launched: " + diagnostic);
    if (!child)
        return;
    auto settled = wait_until_quiet(child->pid(), 20ms, 5s, diagnostic);
    demo_test::require(settled, "a quiet tree is observed as settled: " + diagnostic);
    child->terminate(2s);
    demo_test::require(child->reaped(), "quiet child reaped");
}

void the_monitor_keeps_the_largest_sample() {
    TreeMemoryMonitor monitor{::getpid(), 5ms};
    std::string diagnostic;
    demo_test::require(monitor.start(diagnostic), "the sampler starts: " + diagnostic);
    std::this_thread::sleep_for(60ms);
    MemoryTotals peak;
    demo_test::require(monitor.stop(peak, diagnostic), "a sample was taken: " + diagnostic);
    demo_test::require(peak.pss_bytes > 0, "the peak is a real measurement");
    demo_test::require(peak.processes >= 1, "the peak covers the tree");
}

#else
void unsupported_counters_do_not_report_success() {
    MemoryTotals totals{1, 1, 1, 1};
    std::string diagnostic;
    demo_test::require(!sample_process_tree(::getpid(), totals, diagnostic),
                       "unsupported sampling fails");
    demo_test::require_contains(diagnostic, "unsupported",
                                "unsupported sampling has an explicit diagnostic");
    demo_test::require(totals.processes == 0 && totals.rss_bytes == 0 && totals.pss_bytes == 0,
                       "no fabricated measurement");
    demo_test::require(!wait_until_quiet(::getpid(), 20ms, 5s, diagnostic),
                       "unsupported settling fails");
    demo_test::require_contains(diagnostic, "unsupported",
                                "settling does not falsely report a disappeared process");
    TreeMemoryMonitor monitor{::getpid(), 5ms};
    demo_test::require(!monitor.start(diagnostic),
                       "unsupported monitoring fails before starting a thread");
    demo_test::require_contains(diagnostic, "unsupported",
                                "monitor start explains the unavailable counter");
    demo_test::require(!monitor.stop(totals, diagnostic),
                       "unsupported monitoring cannot produce a peak");
    demo_test::require_contains(diagnostic, "unsupported",
                                "monitor stop explains the unavailable counter");
}
#endif

} // namespace

int main() {
#if defined(__linux__)
    the_owning_tree_is_accounted_for();
    a_missing_root_is_not_an_empty_sample();
    a_quiet_tree_settles();
    the_monitor_keeps_the_largest_sample();
#else
    unsupported_counters_do_not_report_success();
#endif
    return demo_test::finish();
}
