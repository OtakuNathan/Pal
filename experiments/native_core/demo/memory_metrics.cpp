#include "memory_metrics.hpp"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string_view>
#include <sstream>
#include <thread>

namespace pal::native_v1::demo {
namespace {

#if defined(__linux__)
constexpr auto kSamplePause = std::chrono::milliseconds{10};

struct ProcStat {
    pid_t pid{0};
    pid_t ppid{0};
    std::uint64_t cpu_ticks{0};
};

std::optional<ProcStat> read_stat(pid_t pid) {
    std::ifstream stream(std::filesystem::path{"/proc"} / std::to_string(pid) / "stat");
    if (!stream) {
        return std::nullopt;
    }
    std::string line;
    if (!std::getline(stream, line)) {
        return std::nullopt;
    }
    // The command name is parenthesised and may itself contain ')' and spaces.
    auto const open = line.find('(');
    auto const close = line.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close + 2 >= line.size()) {
        return std::nullopt;
    }
    std::istringstream tail{line.substr(close + 2)};
    std::string state;
    ProcStat stat{pid, 0, 0};
    std::uint64_t ignored = 0;
    if (!(tail >> state >> stat.ppid)) {
        return std::nullopt;
    }
    // pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime
    for (int field = 0; field < 8; ++field) {
        if (!(tail >> ignored)) {
            return std::nullopt;
        }
    }
    std::uint64_t utime = 0;
    std::uint64_t stime = 0;
    if (!(tail >> utime >> stime)) {
        return std::nullopt;
    }
    stat.cpu_ticks = utime + stime;
    return stat;
}

std::map<pid_t, ProcStat> collect_stats() {
    std::map<pid_t, ProcStat> stats;
    std::error_code error;
    std::filesystem::directory_iterator directory{"/proc", error};
    if (error) {
        return stats;
    }
    for (auto const& entry : directory) {
        std::string const name = entry.path().filename().string();
        if (name.empty() || !std::isdigit(static_cast<unsigned char>(name.front()))) {
            continue;
        }
        pid_t const pid = static_cast<pid_t>(std::stol(name));
        if (auto stat = read_stat(pid)) {
            stats.emplace(pid, *stat);
        }
    }
    return stats;
}

// Breadth-first over parent links so a re-parented or vanished process is simply
// absent instead of an error.
std::vector<pid_t> tree_of(std::map<pid_t, ProcStat> const& stats, pid_t root) {
    std::map<pid_t, std::vector<pid_t>> children;
    for (auto const& [pid, stat] : stats) {
        children[stat.ppid].push_back(pid);
    }
    std::vector<pid_t> order;
    if (stats.find(root) == stats.end()) {
        return order;
    }
    order.push_back(root);
    for (std::size_t index = 0; index < order.size(); ++index) {
        auto const found = children.find(order[index]);
        if (found == children.end()) {
            continue;
        }
        for (pid_t const child : found->second) {
            if (child != order[index]) {
                order.push_back(child);
            }
        }
    }
    return order;
}

std::optional<std::uint64_t> read_kib_field(std::filesystem::path const& file,
                                            std::string_view key) {
    std::ifstream stream(file);
    if (!stream) {
        return std::nullopt;
    }
    std::string line;
    while (std::getline(stream, line)) {
        if (line.rfind(key, 0) != 0) {
            continue;
        }
        std::istringstream values{line.substr(key.size())};
        std::uint64_t kib = 0;
        if (values >> kib) {
            return kib;
        }
        return std::nullopt;
    }
    return std::nullopt;
}

bool read_process_memory(pid_t pid, MemoryTotals& totals) {
    std::filesystem::path const base = std::filesystem::path{"/proc"} / std::to_string(pid);
    auto const pss = read_kib_field(base / "smaps_rollup", "Pss:");
    auto const rss = read_kib_field(base / "smaps_rollup", "Rss:");
    if (pss && rss) {
        totals.pss_bytes += *pss * 1024;
        totals.rss_bytes += *rss * 1024;
        return true;
    }
    if (auto const status_rss = read_kib_field(base / "status", "VmRSS:")) {
        totals.rss_bytes += *status_rss * 1024;
    }
    return false;
}

#else
constexpr auto kUnsupported = "Linux /proc process-tree counters are unsupported on this platform";
#endif

} // namespace

bool sample_process_tree(pid_t root, MemoryTotals& totals, std::string& diagnostic) {
    totals = MemoryTotals{};
#if defined(__linux__)
    auto const stats = collect_stats();
    if (stats.find(root) == stats.end()) {
        diagnostic =
            "/proc counters are unavailable for the process tree rooted at " + std::to_string(root);
        return false;
    }
    for (pid_t const pid : tree_of(stats, root)) {
        ++totals.processes;
        if (!read_process_memory(pid, totals)) {
            ++totals.unreadable;
        }
    }
    diagnostic.clear();
    return true;
#else
    (void)root;
    diagnostic = kUnsupported;
    return false;
#endif
}

bool wait_until_quiet(pid_t root, std::chrono::milliseconds quiet,
                      std::chrono::milliseconds timeout, std::string& diagnostic) {
#if defined(__linux__)
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    auto const started = std::chrono::steady_clock::now();
    std::uint64_t previous = 0;
    bool have_previous = false;
    auto changed_at = started;
    while (std::chrono::steady_clock::now() < deadline) {
        auto const stats = collect_stats();
        std::uint64_t total = 0;
        bool have_root = false;
        for (pid_t const pid : tree_of(stats, root)) {
            auto const found = stats.find(pid);
            if (found == stats.end()) {
                continue;
            }
            total += found->second.cpu_ticks;
            have_root = have_root || pid == root;
        }
        if (!have_root) {
            diagnostic =
                "process tree rooted at " + std::to_string(root) + " disappeared while settling";
            return false;
        }
        if (!have_previous || total != previous) {
            previous = total;
            have_previous = true;
            changed_at = std::chrono::steady_clock::now();
        } else if (std::chrono::steady_clock::now() - changed_at >= quiet) {
            diagnostic.clear();
            return true;
        }
        std::this_thread::sleep_for(kSamplePause);
    }
    diagnostic = "process tree did not stay CPU-quiet for " + std::to_string(quiet.count()) +
                 " ms before the timeout";
    return false;
#else
    (void)root;
    (void)quiet;
    (void)timeout;
    diagnostic = kUnsupported;
    return false;
#endif
}

TreeMemoryMonitor::TreeMemoryMonitor(pid_t root, std::chrono::milliseconds interval)
    : root_{root}, interval_{interval} {}

TreeMemoryMonitor::~TreeMemoryMonitor() {
    MemoryTotals ignored;
    std::string diagnostic;
    stop(ignored, diagnostic);
}

bool TreeMemoryMonitor::start(std::string& diagnostic) {
#if defined(__linux__)
    if (running_) {
        diagnostic.clear();
        return true;
    }
    running_ = true;
    try {
        thread_ = std::thread([this] { run(); });
    } catch (std::exception const& error) {
        running_ = false;
        diagnostic = std::string{"cannot start the memory sampler: "} + error.what();
        return false;
    }
    diagnostic.clear();
    return true;
#else
    diagnostic = kUnsupported;
    return false;
#endif
}

bool TreeMemoryMonitor::stop(MemoryTotals& peak, std::string& diagnostic) {
#if defined(__linux__)
    running_ = false;
    if (thread_.joinable()) {
        thread_.join();
    }
    std::lock_guard<std::mutex> lock{mutex_};
    if (!have_sample_) {
        diagnostic = failure_.empty() ? "no whole-tree memory sample could be read" : failure_;
        return false;
    }
    peak = peak_;
    diagnostic.clear();
    return true;
#else
    peak = MemoryTotals{};
    diagnostic = kUnsupported;
    return false;
#endif
}

void TreeMemoryMonitor::run() {
    while (running_) {
        MemoryTotals totals;
        std::string diagnostic;
        if (sample_process_tree(root_, totals, diagnostic)) {
            std::lock_guard<std::mutex> lock{mutex_};
            ++samples_;
            if (!have_sample_ || totals.pss_bytes > peak_.pss_bytes) {
                peak_ = totals;
                have_sample_ = true;
            }
        } else {
            std::lock_guard<std::mutex> lock{mutex_};
            failure_ = diagnostic;
        }
        std::this_thread::sleep_for(interval_);
    }
}

} // namespace pal::native_v1::demo
