#pragma once
#include <optional>
#include <string>
#include <variant>
#include <utility>
#include <vector>

namespace pal::native_v1::model::settings {
enum class Code { ok, unavailable, invalid, storage, stale, busy };
enum class Extent { not_applied, committed, unknown };
struct Reply {
    Code code = Code::ok;
    int sqlite_code = 0, cleanup_code = 0;
    Extent extent = Extent::not_applied;
    std::optional<std::string> value{};
    explicit operator bool() const noexcept {
        return code == Code::ok;
    }
};
enum class Kind { active, effort, literal };
struct Key {
    Kind kind;
    std::string endpoint;
};
struct Configure {
    std::string path;
};
struct Read {
    Key key;
};
struct Write {
    Key key;
    std::string value, timestamp;
};
// The database commit owns the comparison AND the two writes, not a
// sequence of independently authorized repository setter calls.
struct Commit {
    std::optional<std::string> expected_active;
    std::string target, effort, timestamp;
};
struct Expectation {
    std::string key;
    std::optional<std::string> value;
};
struct Entry {
    std::string key, value;
};
// A plugin's cold transaction contributes detached reads and writes; the
// owner validates every read and applies the complete batch atomically.
struct Batch {
    std::vector<Expectation> expected;
    std::vector<Entry> writes;
    std::string timestamp;
};
// An explicit coherent observation and optional fixed-key patch. The
// storage owner returns the actual before/after values, including effects
// of SQLite constraints and triggers, not the caller's proposed writes.
struct SnapshotCommand {
    std::vector<std::string> keys;
    std::vector<Entry> writes;
    std::string timestamp;
};
struct SnapshotReceipt {
    Reply storage;
    std::vector<Expectation> previous{}, current{};
};
// Cold settings facts; model strategy supplies the admitted vocabulary.
struct EffortQuery {
    std::string endpoint;
    std::vector<std::string> declared;
    std::optional<std::vector<std::string>> allowed;
    std::string default_level;
    bool persist = false;
    std::string timestamp;
};
struct EffortResolution {
    Reply storage;
    bool declaration_valid = true;
    std::optional<std::string> effective{};
    bool needs_persistence = false;
};
struct EffortBatchQuery {
    std::vector<EffortQuery> entries;
};
struct EffortBatchResolution {
    // Lane admission and per-setting storage outcomes are distinct.
    Reply dispatch;
    std::vector<EffortResolution> entries{};
};
struct SelectionCapture {
    bool inventory = false;
    std::vector<EffortQuery> entries;
};
struct SelectionPublication {
    bool endpoint_changed = false;
    std::string endpoint, effort;
};
using SelectionCommand = std::variant<SelectionCapture, SelectionPublication, Write>;
// Detached strategy facts for the L1 opening. Never persisted as settings.
struct EffortRouteRules {
    std::string model, shape, origin;
    std::vector<std::string> endpoints, levels;
    std::vector<std::pair<std::string, std::vector<std::string>>> append_from;
    bool updates;
};
struct SelectionView {
    std::optional<std::string> active, observed;
    std::string effort;
    std::optional<EffortRouteRules> route{};
};
struct SelectionReceipt {
    Reply storage;
    std::optional<SelectionView> view{};
    std::optional<std::string> rejected_declaration{};
    std::vector<Entry> levels{};
};
using Command = std::variant<Configure, Read, Write, Commit, Batch>;
}
