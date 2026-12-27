#pragma once

#include "pal_native/demo.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pal::native_v1::demo {

// One measured quantity with its unit and the condition that makes it comparable.
// An absent value is an explicitly unavailable observation, never a zero.
struct Measurement {
    std::string name;
    std::string unit;
    std::optional<std::uint64_t> value;
    std::string note;
};

struct LaneRecordCount {
    std::string lane;
    std::uint64_t native_records{0};
    std::uint64_t reference_records{0};
};

// Everything the report text needs beyond the returned Report: the requested
// observation, the exact workload, checks, measurements and reproduction commands.
struct RunSummary {
    DemoInput input{};
    std::filesystem::path native_evidence_dir;
    std::filesystem::path reference_evidence_dir;
    std::string corpus_file;
    std::string corpus_sha256;
    std::uint64_t corpus_bytes{0};
    std::uint64_t fixture_inputs{0};
    std::vector<std::string> checks;
    std::vector<Measurement> measurements;
    std::vector<LaneRecordCount> lanes;
    std::vector<std::string> commands;
    std::vector<std::string> out_of_scope;
};

// Deterministic report text: no clocks, paths of this run only, one section per
// requested observation. Reads only its arguments so the same run data always
// renders the same report.
std::string render_report(Report const& report, RunSummary const& summary);

// Create missing parents, write `content` to a sibling temporary file and rename it
// into place, so a reader never observes a partial report or stop marker.
bool write_file_atomic(std::filesystem::path const& path, std::string_view content,
                       std::string& diagnostic);

} // namespace pal::native_v1::demo
