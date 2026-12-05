#include "test_support.hpp"

#include "memory_metrics.hpp"

#include <chrono>
#include <thread>

#include <unistd.h>

namespace {

using namespace pal::native_v1::demo;
using namespace std::chrono_literals;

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
    demo_test::require(wait_until_quiet(::getpid(), 20ms, 5s, diagnostic),
                       "a quiet tree is observed as settled: " + diagnostic);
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

} // namespace

int main() {
    the_owning_tree_is_accounted_for();
    a_missing_root_is_not_an_empty_sample();
    a_quiet_tree_settles();
    the_monitor_keeps_the_largest_sample();
    return demo_test::finish();
}
