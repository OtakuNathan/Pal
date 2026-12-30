#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include "pal_native/text_trim.hpp"
#include <variant>
#include <array>
#include <cerrno>
#include <sys/stat.h>

namespace pal::native_v1::history::role_memory_source {
inline constexpr unsigned contract_version = 1;
inline constexpr std::size_t max_source = 2 * 1024 * 1024, max_payload = 64 * 1024 * 1024;
enum class Code {
    valid,
    invalid_source,
    missing_workflow,
    workflow_mismatch,
    missing_node,
    node_mismatch,
    stale_node,
    storage,
    malformed_row,
    invalid_version,
    cutover_pending,
    schema,
    root_changed
};
enum class Stage { input, open, begin, workflow, node, commit, cleanup, fence, schema };
struct Receipt {
    Code code = Code::invalid_source;
    Stage stage = Stage::input;
    int sqlite_code = 0, system_code = 0;
};
struct Source {
    std::string workflow, task, epoch, node;
    bool requires_accepted = false;
};
using SourceOutcome = std::variant<Source, Receipt>;

// Only producer-owned typed facts are read. The remaining JSON members
// are opaque and never become an execution command or an access path.
inline std::optional<std::string_view> field(ir::JsonObjectMembers const* fields,
                                             std::string_view name) {
    for (auto value = (*fields).cbegin(); value != (*fields).cend(); ++value)
        if (value->key == name)
            return value->value;
    return {};
}
inline std::optional<std::string> identifier(std::optional<std::string_view> raw, bool optional) {
    if (!raw || *raw == "null")
        return optional ? std::optional<std::string>{std::string{}} : std::nullopt;
    auto parsed = ir::parse_json(*raw);
    auto* value = std::get_if<ir::Json>(&parsed);
    if (!value || !value->is_string())
        return {};
    auto decoded = value->get<std::string>();
    if (decoded.size() > 4096 || decoded.find('\0') != decoded.npos ||
        (!optional && text::strip(decoded).empty()))
        return {};
    return decoded;
}
inline SourceOutcome parse_source(std::string input) {
    if (input.empty() || input.size() > max_source)
        return Receipt{Code::invalid_source};
    auto parsed = ir::split_json_object_strict(input);
    auto* fields = std::get_if<ir::JsonObjectMembers>(&parsed);
    if (!fields)
        return Receipt{Code::invalid_source};
    auto workflow = identifier(field(fields, "workflow_id"), false),
         task = identifier(field(fields, "task_id"), false);
    auto deps = field(fields, "source_dependencies");
    if (!workflow || !task || !deps)
        return Receipt{Code::invalid_source};
    auto dependency = ir::split_json_object_strict(*deps);
    auto* members = std::get_if<ir::JsonObjectMembers>(&dependency);
    if (!members)
        return Receipt{Code::invalid_source};
    auto epoch = identifier(field(members, "epoch_id"), true),
         node = identifier(field(members, "node_run_id"), true);
    auto accepted = field(members, "requires_accepted");
    if (!epoch || !node ||
        (accepted && *accepted != "null" && *accepted != "false" && *accepted != "true") ||
        (accepted == "true" && node->empty()))
        return Receipt{Code::invalid_source};
    return Source{*transfer::move(workflow), *transfer::move(task), *transfer::move(epoch),
                  *transfer::move(node), accepted == "true"};
}

struct Row {
    std::string workflow, state, payload;
};
using RowOutcome = std::variant<Row, Receipt>;
inline RowOutcome observe_row(sqlite3* database, std::string_view type, std::string id,
                              Stage stage) {
    auto malformed = Receipt{Code::malformed_row, stage};
    auto missing =
        Receipt{stage == Stage::workflow ? Code::missing_workflow : Code::missing_node, stage};
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(
        database,
        "SELECT workflow_id,state,version,payload_json FROM bunshin_aggregate_snapshots WHERE aggregate_type=? AND aggregate_id=?",
        -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return Receipt{Code::storage, stage, code};
    if (code = sqlite::bind_text(raw, 1, type); code != SQLITE_OK)
        return Receipt{Code::storage, stage, code};
    if (code = sqlite::bind_text(raw, 2, id); code != SQLITE_OK)
        return Receipt{Code::storage, stage, code};
    code = sqlite3_step(raw);
    if (code == SQLITE_DONE)
        return missing;
    if (code != SQLITE_ROW)
        return Receipt{Code::storage, stage, code};
    if (sqlite3_column_type(raw, 2) != SQLITE_INTEGER || sqlite3_column_int64(raw, 2) <= 0 ||
        sqlite3_column_type(raw, 3) != SQLITE_TEXT ||
        static_cast<std::size_t>(sqlite3_column_bytes(raw, 3)) > max_payload)
        return malformed;
    auto wf = sqlite::column_text(raw, 0), state = sqlite::column_text(raw, 1),
         payload = sqlite::column_text(raw, 3);
    if (!wf.valid || !wf.value || !state.valid || !state.value || !payload.valid ||
        !payload.value || wf.value->find('\0') != wf.value->npos || state.value->empty() ||
        state.value->find('\0') != state.value->npos)
        return malformed;
    Row value{std::exchange(*wf.value, {}), std::exchange(*state.value, {}),
              std::exchange(*payload.value, {})};
    code = sqlite3_step(raw);
    if (code != SQLITE_DONE)
        return code == SQLITE_ROW ? malformed : Receipt{Code::storage, stage, code};
    return value;
}
inline Receipt observe_schema(sqlite3* database) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(
        database,
        "SELECT schema_value FROM bunshin_schema_meta WHERE schema_key='schema_version' AND NOT EXISTS "
        "(SELECT 1 FROM sqlite_schema WHERE type='table' AND name='bunshin_v2_schema_meta')",
        -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return {Code::storage, Stage::schema, code};
    code = sqlite3_step(raw);
    if (code != SQLITE_ROW)
        return code == SQLITE_DONE ? Receipt{Code::schema, Stage::schema}
                                   : Receipt{Code::storage, Stage::schema, code};
    auto version = sqlite::column_text(raw, 0);
    if (!version.valid || !version.value || *version.value != "32")
        return {Code::schema, Stage::schema};
    code = sqlite3_step(raw);
    if (code != SQLITE_DONE)
        return code == SQLITE_ROW ? Receipt{Code::schema, Stage::schema}
                                  : Receipt{Code::storage, Stage::schema, code};
    return {Code::valid, Stage::schema};
}
inline Receipt inspect(sqlite3* database, Source source) {
    auto schema = observe_schema(database);
    if (schema.code != Code::valid)
        return schema;
    auto workflow = observe_row(database, "workflow", source.workflow, Stage::workflow);
    if (auto* failed = std::get_if<Receipt>(&workflow))
        return *failed;
    auto row = std::get<Row>(transfer::move(workflow));
    auto parsed = ir::split_json_object_strict(row.payload);
    auto* fields = std::get_if<ir::JsonObjectMembers>(&parsed);
    if (!fields)
        return {Code::malformed_row, Stage::workflow};
    auto task = identifier(field(fields, "task_id"), false);
    auto epoch = identifier(field(fields, "execution_epoch_id"), true);
    if (!task || !epoch)
        return {Code::malformed_row, Stage::workflow};
    if (*task != source.task || (!source.epoch.empty() && *epoch != source.epoch))
        return {Code::workflow_mismatch, Stage::workflow};
    if (source.node.empty())
        return {Code::valid, Stage::commit};
    auto node = observe_row(database, "dag_node_run", std::exchange(source.node, {}), Stage::node);
    if (auto* failed = std::get_if<Receipt>(&node))
        return *failed;
    auto selected = std::get<Row>(transfer::move(node));
    if (selected.workflow != source.workflow)
        return {Code::node_mismatch, Stage::node};
    if (selected.state == "STALE" || selected.state == "SUPERSEDED" ||
        selected.state == "CANCELLED" || (source.requires_accepted && selected.state != "ACCEPTED"))
        return {Code::stale_node, Stage::node};
    auto node_payload = ir::split_json_object_strict(selected.payload);
    auto* node_fields = std::get_if<ir::JsonObjectMembers>(&node_payload);
    if (!node_fields)
        return {Code::malformed_row, Stage::node};
    auto node_epoch = identifier(field(node_fields, "epoch_id"), true);
    if (!node_epoch)
        return {Code::malformed_row, Stage::node};
    if (!source.epoch.empty() && *node_epoch != source.epoch)
        return {Code::node_mismatch, Stage::node};
    return {Code::valid, Stage::commit};
}
struct FileIdentity {
    dev_t device{};
    ino_t inode{};
    friend bool operator==(FileIdentity, FileIdentity) = default;
};
using PhysicalIdentity = std::array<FileIdentity, 3>;
using PhysicalOutcome = std::variant<PhysicalIdentity, Receipt>;
inline PhysicalOutcome physical_admission(std::string root) {
    if (root.empty() || root.find('\0') != root.npos)
        return Receipt{Code::storage, Stage::open, SQLITE_CANTOPEN};
    const auto data = root + "/data", role = data + "/bunshin";
    struct stat marker{};
    if (::lstat((data + "/.bunshin-archive-cutover.json").c_str(), &marker) == 0)
        return Receipt{Code::cutover_pending, Stage::fence};
    if (errno != ENOENT)
        return Receipt{Code::storage, Stage::fence, 0, errno};
    const std::array paths{data, role, role + "/bunshin.sqlite3"};
    PhysicalIdentity identity{};
    for (std::size_t i = 0; i < paths.size(); ++i) {
        struct stat st{};
        if (::lstat(paths[i].c_str(), &st) != 0)
            return Receipt{Code::storage, Stage::open, 0, errno};
        if (i == 2 ? !S_ISREG(st.st_mode) : !S_ISDIR(st.st_mode))
            return Receipt{Code::storage, Stage::open, 0, EINVAL};
        identity[i].device = st.st_dev;
        identity[i].inode = st.st_ino;
    }
    return identity;
}
// The root comes from the cold Manager binding, never from proposal data.
// One read-only SQLite snapshot owns both observations. No schema creation,
// WAL bypass, mutation, external connection, or implicit retry is provided.
inline Receipt verify(std::string root, std::string input) {
    auto source = parse_source(transfer::move(input));
    if (auto* failed = std::get_if<Receipt>(&source))
        return *failed;
    auto before = physical_admission(root);
    if (auto* failed = std::get_if<Receipt>(&before))
        return *failed;
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2((root + "/data/bunshin/bunshin.sqlite3").c_str(), &raw,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database database(raw);
    if (code != SQLITE_OK)
        return {Code::storage, Stage::open, code};
    if (code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return {Code::storage, Stage::begin, code};
    auto result = inspect(raw, std::get<Source>(transfer::move(source)));
    if (code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return {Code::storage, Stage::commit, code};
    if (code = sqlite3_close(database.release()); code != SQLITE_OK) {
        sqlite3_close_v2(raw);
        return {Code::storage, Stage::cleanup, code};
    }
    auto after = physical_admission(transfer::move(root));
    if (auto* failed = std::get_if<Receipt>(&after))
        return *failed;
    if (std::get<PhysicalIdentity>(before) != std::get<PhysicalIdentity>(after))
        return {Code::root_changed, Stage::fence};
    return result;
}
}
