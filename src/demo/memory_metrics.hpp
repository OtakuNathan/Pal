#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

namespace pal::native_v1::demo {

// Whole-tree accounting for one isolated experiment tree. `processes` counts the
// processes that contributed, `unreadable` those whose counters were unavailable, so
// partial coverage can never be mistaken for a complete sample.
struct MemoryTotals {
    std::uint64_t pss_bytes{0};
    std::uint64_t rss_bytes{0};
    std::size_t processes{0};
    std::size_t unreadable{0};
};

// Sum PSS/RSS over the tree rooted at `root` (root included) from Linux /proc.
// False plus a diagnostic on other platforms or when counters are unavailable.
bool sample_process_tree(pid_t root, MemoryTotals& totals, std::string& diagnostic);

// Wait until the tree's accumulated CPU time has stopped growing for `quiet`, so two
// paths are sampled at comparable idle points. False on timeout/unavailable counters.
bool wait_until_quiet(pid_t root, std::chrono::milliseconds quiet,
                      std::chrono::milliseconds timeout, std::string& diagnostic);

// Peak whole-tree sample over one bounded Linux run, taken on its own thread.
// Other platforms reject start/stop with an explicit unsupported diagnostic.
class TreeMemoryMonitor {
  public:
    TreeMemoryMonitor(pid_t root, std::chrono::milliseconds interval);
    ~TreeMemoryMonitor();
    TreeMemoryMonitor(TreeMemoryMonitor const&) = delete;
    TreeMemoryMonitor& operator=(TreeMemoryMonitor const&) = delete;

    bool start(std::string& diagnostic);
    // Joins the sampler and returns the largest observed sample. False plus a
    // diagnostic when no sample could be read at all.
    bool stop(MemoryTotals& peak, std::string& diagnostic);

  private:
    void run();

    pid_t root_;
    std::chrono::milliseconds interval_;
    std::thread thread_;
    std::mutex mutex_;
    MemoryTotals peak_{};
    bool running_{false};
    bool have_sample_{false};
    std::size_t samples_{0};
    std::string failure_;
};

} // namespace pal::native_v1::demo
