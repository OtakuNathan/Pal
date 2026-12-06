#include "report.hpp"

#include "demo_input.hpp"

#include <fstream>
#include <system_error>
#include <utility>

namespace pal::native_v1::demo {
namespace {

void render_bullets(std::string& out, std::string_view title, std::vector<std::string> const& lines,
                    std::string_view empty) {
    out += "\n";
    out += title;
    out += "\n";
    if (lines.empty()) {
        out += "  ";
        out += empty;
        out += "\n";
        return;
    }
    for (std::string const& line : lines) {
        out += "  - ";
        out += line;
        out += "\n";
    }
}

} // namespace

std::string render_report(Report const& report, RunSummary const& summary) {
    std::string out;
    out += "pal-native-demo report\n";
    out += "mode: ";
    out += mode_name(summary.input.mode);
    out += "\nscript: ";
    out += script_name(summary.input.replay.script);
    out += "\nwire: ";
    out += wire_name(summary.input.replay.wire);
    out += "\nverdict: ";
    out += report.matched ? "MATCH" : "DIFFERENCE";
    out += "\nreport directory: ";
    out += report.directory.string();
    out += "\n";

    out += "\nworkload\n";
    out += "  corpus file: " + summary.corpus_file + "\n";
    out += "  corpus sha256: " + summary.corpus_sha256 + "\n";
    out += "  corpus bytes: " + std::to_string(summary.corpus_bytes) + "\n";
    out += "  fixture ingress envelopes: " + std::to_string(summary.fixture_inputs) + "\n";
    out += "  native evidence: " + summary.native_evidence_dir.string() + "\n";
    if (!summary.reference_evidence_dir.empty()) {
        out += "  reference evidence: " + summary.reference_evidence_dir.string() + "\n";
    }

    render_bullets(out, "checks run", summary.checks, "(none recorded)");
    render_bullets(out, "differences", report.differences, "(none)");
    render_bullets(out, "unavailable observations", report.unavailable, "(none)");

    out += "\nmeasurements\n";
    if (summary.measurements.empty()) {
        out += "  (none recorded)\n";
    }
    for (Measurement const& measurement : summary.measurements) {
        out += "  " + measurement.name + ": ";
        out += measurement.value ? std::to_string(*measurement.value) : std::string{"unavailable"};
        if (measurement.value) {
            out += " " + measurement.unit;
        }
        out += " [" + measurement.note + "]\n";
    }

    out += "\nrecords compared\n";
    if (summary.lanes.empty()) {
        out += "  (no comparison performed)\n";
    }
    for (LaneRecordCount const& lane : summary.lanes) {
        out += "  " + lane.lane + ": native " + std::to_string(lane.native_records) +
               ", reference " + std::to_string(lane.reference_records) + "\n";
    }

    render_bullets(out, "out of scope", summary.out_of_scope, "(none recorded)");
    render_bullets(out, "reproduce", summary.commands, "(no command recorded)");
    return out;
}

bool write_file_atomic(std::filesystem::path const& path, std::string_view content,
                       std::string& diagnostic) {
    std::error_code error;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            diagnostic = "cannot create " + path.parent_path().string() + ": " + error.message();
            return false;
        }
    }
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            diagnostic = "cannot open " + temporary.string() + " for writing";
            return false;
        }
        stream.write(content.data(), static_cast<std::streamsize>(content.size()));
        stream.flush();
        if (!stream) {
            diagnostic = "cannot write " + temporary.string();
            return false;
        }
    }
    std::filesystem::rename(temporary, path, error);
    if (error) {
        diagnostic = "cannot publish " + path.string() + ": " + error.message();
        return false;
    }
    diagnostic.clear();
    return true;
}

} // namespace pal::native_v1::demo
