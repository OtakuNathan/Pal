#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "endpoint_history_guard.hpp"
#include "endpoint_role_quiescence.hpp"
#include "../persistence/runtime_key.hpp"
#include "../security/fernet.hpp"
#include "../history/role_checkpoint_auth.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <filesystem>
#include <tuple>

namespace pal::native_v1::bootstrap {
// Read-only route evidence. No decrypted checkpoint, task body, artifact
// content, secret or worker control surface is returned to the caller.
enum class RoleHistoryCode {
    ok,
    database,
    schema,
    key,
    envelope,
    authentication,
    history,
    artifact,
    quiescence
};
struct RoleHistoryFailure {
    RoleHistoryCode code;
    int system{};
};
struct RoleHistoryReceipt {
    std::set<std::string, std::less<>> bindings;
    std::vector<RoleGroupIdentity> groups;
    std::uint64_t checkpoints{}, assignments{}, artifact_refs{};
};
using RoleHistoryOutcome = std::variant<RoleHistoryReceipt, RoleHistoryFailure>;
namespace role_history_detail {
namespace p = persistence;
namespace f = security::fernet;
constexpr std::size_t max_bytes = p::max_record;
inline p::Json const* field(p::Json const* value, char const* key) noexcept {
    if (!value->is_object())
        return nullptr;
    auto it = value->find(key);
    return it == value->end() ? nullptr : std::addressof(*it);
}
inline std::optional<std::string> text(p::Json const* value, char const* key) {
    auto item = field(value, key);
    if (!item || !item->is_string())
        return {};
    auto result = item->get<std::string>();
    if (result.find('\0') != result.npos)
        return {};
    return result;
}
inline std::optional<std::uint64_t> positive(p::Json const* value, char const* key) noexcept {
    auto item = field(value, key);
    if (!item || !item->is_number_integer())
        return {};
    if (item->is_number_unsigned())
        return item->get<std::uint64_t>() ? std::optional(item->get<std::uint64_t>())
                                          : std::nullopt;
    auto number = item->get<std::int64_t>();
    return number > 0 ? std::optional(static_cast<std::uint64_t>(number)) : std::nullopt;
}
inline std::optional<p::Json> parse(std::string_view value) {
    // Same bounded native JSON scanner used at the other typed IR edges.
    // It checks depth, nodes, raw NUL and duplicate keys while constructing
    // the value rather than after an unbounded DOM has already been built.
    auto parsed = ir::parse_json(value);
    auto* accepted = std::get_if<ir::Json>(&parsed);
    if (!accepted)
        return {};
    return p::Json(std::get<ir::Json>(transfer::move(parsed)));
}
inline void endpoint_refs(p::Json const* value, std::set<std::string, std::less<>>* refs) {
    if (value->is_object()) {
        for (auto it = value->begin(); it != value->end(); ++it) {
            if ((it.key() == "preferred_endpoint_id" || it.key() == "preferred_llm_endpoint_id" ||
                 it.key() == "endpoint_id") &&
                it->is_string())
                refs->insert(it->get<std::string>());
            endpoint_refs(&*it, refs);
        }
    } else if (value->is_array())
        for (auto item = (*value).cbegin(); item != (*value).cend(); ++item)
            endpoint_refs(&*item, refs);
}
inline std::variant<f::Key, RoleHistoryFailure> checkpoint_key(std::string root) {
    auto key = history::role_checkpoint_auth::checkpoint_key(transfer::move(root));
    if (auto* fail = std::get_if<history::role_checkpoint_auth::KeyFailure>(&key))
        return RoleHistoryFailure{RoleHistoryCode::key, fail->system};
    return std::get<f::Key>(transfer::move(key));
}
namespace auth = history::role_checkpoint_auth;
// Project only the memory history required by the offline route observer.
// The authenticated snapshot header and opaque other modules have already
// been checked by the shared owner; do not force their values into a DOM.
inline EndpointHistoryReceipt checkpoint_history(std::string_view snapshot,
                                                 std::uint64_t sequence) {
    auto fail = [sequence] {
        return EndpointHistoryReceipt{EndpointHistoryCode::schema, {}, sequence, {}};
    };
    auto opened = ir::split_json_object_strict(snapshot);
    if (!std::holds_alternative<ir::JsonObjectMembers>(opened))
        return fail();
    auth::FragmentCleanup cleanup{std::get<ir::JsonObjectMembers>(transfer::move(opened))};
    auto const* fields = &cleanup.fields;
    auto modules = auth::field(fields, "modules");
    if (!auth::object(modules))
        return fail();
    auto split_modules = ir::split_json_object_strict(*modules);
    if (!std::holds_alternative<ir::JsonObjectMembers>(split_modules))
        return fail();
    auth::FragmentCleanup module_cleanup{
        std::get<ir::JsonObjectMembers>(transfer::move(split_modules))};
    auto const* module_fields = &module_cleanup.fields;
    auto memory = auth::field(module_fields, "memory");
    if (!auth::object(memory))
        return fail();
    auto split_memory = ir::split_json_object_strict(*memory);
    if (!std::holds_alternative<ir::JsonObjectMembers>(split_memory))
        return fail();
    auth::FragmentCleanup memory_cleanup{
        std::get<ir::JsonObjectMembers>(transfer::move(split_memory))};
    auto const* memory_fields = &memory_cleanup.fields;
    auto version = auth::as_string(auth::field(memory_fields, "schema_version"));
    auto payload = auth::field(memory_fields, "payload");
    if (!version || !auth::object(payload))
        return fail();
    auto split_payload = ir::split_json_object_strict(*payload);
    if (!std::holds_alternative<ir::JsonObjectMembers>(split_payload))
        return fail();
    auth::FragmentCleanup payload_cleanup{
        std::get<ir::JsonObjectMembers>(transfer::move(split_payload))};
    auto const* payload_fields = &payload_cleanup.fields;
    auto turns_raw = auth::field(payload_fields, "l1_turns");
    if (!turns_raw)
        return fail();
    auto turns = parse(*turns_raw);
    if (!turns || !turns->is_array())
        return fail();
    p::Json selected_memory{{"schema_version", *transfer::move(version)},
                            {"payload", {{"l1_turns", *transfer::move(turns)}}}};
    return observe_endpoint_snapshot(
        {{"schema_version", "1"}, {"modules", {{"memory", transfer::move(selected_memory)}}}},
        sequence);
}
inline std::optional<RoleHistoryFailure>
checkpoint_bindings(auth::PublicEnvelope envelope, f::Key const* key, RoleHistoryReceipt* out) {
    auto sequence = envelope.sequence;
    auto opened = auth::authenticate_envelope(transfer::move(envelope), key);
    if (opened.code != auth::Code::ok)
        return RoleHistoryFailure{opened.code == auth::Code::authentication
                                      ? RoleHistoryCode::authentication
                                      : RoleHistoryCode::envelope,
                                  opened.system};
    f::Cleansed plaintext(transfer::move(opened).plaintext);
    auto parsed = ir::split_json_object_strict(plaintext.value);
    if (!std::holds_alternative<ir::JsonObjectMembers>(parsed))
        return RoleHistoryFailure{RoleHistoryCode::envelope};
    auth::FragmentCleanup cleanup{std::get<ir::JsonObjectMembers>(transfer::move(parsed))};
    auto const* fields = &cleanup.fields;
    auto state = auth::field(fields, "coroutine_state"),
         snapshot = auth::field(fields, "runtime_snapshot");
    if (!state || !snapshot)
        return RoleHistoryFailure{RoleHistoryCode::envelope};
    auto history = checkpoint_history(*snapshot, sequence);
    if (!history)
        return RoleHistoryFailure{RoleHistoryCode::history, static_cast<int>(history.code)};
    auto split_state = ir::split_json_object_strict(*state);
    if (!std::holds_alternative<ir::JsonObjectMembers>(split_state))
        return RoleHistoryFailure{RoleHistoryCode::envelope};
    auth::FragmentCleanup state_cleanup{
        std::get<ir::JsonObjectMembers>(transfer::move(split_state))};
    auto const* state_fields = &state_cleanup.fields;
    if (auto preferred = auth::field(state_fields, "preferred_llm_endpoint_id");
        preferred && *preferred != "null") {
        auto endpoint = auth::as_string(preferred);
        if (!endpoint)
            return RoleHistoryFailure{RoleHistoryCode::envelope};
        if (!endpoint->empty())
            history.bindings.insert(*transfer::move(endpoint));
    }
    out->bindings.merge(history.bindings);
    ++out->checkpoints;
    return {};
}
inline bool digest_name(std::string_view value) noexcept {
    return value.size() == 64 && std::ranges::all_of(value, [](unsigned char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}
inline std::optional<RoleHistoryFailure> artifact_bindings(std::filesystem::path role_root,
                                                           p::Json ref, RoleHistoryReceipt* out) {
    if (!ref.is_object())
        return RoleHistoryFailure{RoleHistoryCode::artifact};
    auto digest = text(&ref, "sha256");
    // As in the legacy guard, an absent optional pack is not a reference.
    if (!digest) {
        if (auto raw = field(&ref, "sha256"); raw && !raw->is_null())
            return RoleHistoryFailure{RoleHistoryCode::artifact};
        return {};
    }
    if (digest->empty())
        return {};
    auto type = text(&ref, "artifact_type"), schema = text(&ref, "schema_version"),
         media = text(&ref, "media_type");
    if (!digest_name(*digest) || !type || type->empty() || !schema || schema->empty() || !media ||
        media->empty())
        return RoleHistoryFailure{RoleHistoryCode::artifact};
    p::Descriptor directory(::pal::native_v1::posix::open_file(
        role_root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!directory.valid())
        return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
    for (auto part : {std::string("artifacts"), std::string("sha256"), digest->substr(0, 2)}) {
        p::Descriptor next(::pal::native_v1::posix::open_at(
            directory.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (!next.valid())
            return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
        directory.reset(transfer::move(next));
    }
    p::Descriptor file(::pal::native_v1::posix::open_at(
        directory.get(), digest->c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat info{};
    if (!file.valid() || ::fstat(file.get(), &info))
        return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
    if (!S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) > max_bytes)
        return RoleHistoryFailure{RoleHistoryCode::artifact};
    std::string data(static_cast<std::size_t>(info.st_size), '\0');
    if (!p::read_bytes(file.get(), std::as_writable_bytes(std::span(data))))
        return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
    struct stat after{};
    if (::fstat(file.get(), &after) || after.st_size != info.st_size ||
        after.st_ino != info.st_ino || after.st_dev != info.st_dev)
        return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
    // Authenticate the exact typed reference before interpreting its JSON.
    auto context =
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1)
        return RoleHistoryFailure{RoleHistoryCode::artifact};
    for (auto const* value : {&*type, &*schema, &*media}) {
        static constexpr char separator = 0;
        if (EVP_DigestUpdate(context.get(), value->data(), value->size()) != 1 ||
            EVP_DigestUpdate(context.get(), &separator, 1) != 1)
            return RoleHistoryFailure{RoleHistoryCode::artifact};
    }
    std::array<unsigned char, 32> hash{};
    unsigned size = 0;
    if (EVP_DigestUpdate(context.get(), data.data(), data.size()) != 1 ||
        EVP_DigestFinal_ex(context.get(), hash.data(), &size) != 1 || size != hash.size())
        return RoleHistoryFailure{RoleHistoryCode::artifact};
    std::string encoded;
    constexpr char hex[] = "0123456789abcdef";
    for (auto byte : hash) {
        encoded += hex[byte >> 4];
        encoded += hex[byte & 15];
    }
    if (encoded != *digest)
        return RoleHistoryFailure{RoleHistoryCode::artifact};
    auto parsed = parse(data);
    if (!parsed)
        return RoleHistoryFailure{RoleHistoryCode::artifact};
    endpoint_refs(&*parsed, &out->bindings);
    ++out->artifact_refs;
    return {};
}
template <class Receive>
std::optional<RoleHistoryFailure> rows(sqlite3* database, std::string sql, Receive receive) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(database, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return RoleHistoryFailure{RoleHistoryCode::database, sqlite3_extended_errcode(database)};
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        if (sqlite3_column_type(raw, 0) != SQLITE_TEXT ||
            static_cast<std::size_t>(sqlite3_column_bytes(raw, 0)) > max_bytes * 2)
            return RoleHistoryFailure{RoleHistoryCode::schema};
        auto value = sqlite::column_text(raw, 0);
        if (!value.valid || !value.value)
            return RoleHistoryFailure{RoleHistoryCode::schema};
        if (auto fault = receive(std::exchange(*value.value, {})))
            return fault;
    }
    if (code != SQLITE_DONE)
        return RoleHistoryFailure{RoleHistoryCode::database, sqlite3_extended_errcode(database)};
    return {};
}
template <class Receive>
std::optional<RoleHistoryFailure> checkpoint_rows(sqlite3* database, std::string sql,
                                                  Receive receive) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(database, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return RoleHistoryFailure{RoleHistoryCode::database, sqlite3_extended_errcode(database)};
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        if (sqlite3_column_type(raw, 0) != SQLITE_TEXT ||
            sqlite3_column_type(raw, 1) != SQLITE_TEXT ||
            static_cast<std::size_t>(sqlite3_column_bytes(raw, 0)) > max_bytes ||
            static_cast<std::size_t>(sqlite3_column_bytes(raw, 1)) > max_bytes * 2)
            return RoleHistoryFailure{RoleHistoryCode::schema};
        auto session = sqlite::column_text(raw, 0), record = sqlite::column_text(raw, 1);
        if (!session.valid || !session.value || !record.valid || !record.value)
            return RoleHistoryFailure{RoleHistoryCode::schema};
        if (auto fault =
                receive(std::exchange(*session.value, {}), std::exchange(*record.value, {})))
            return fault;
    }
    if (code != SQLITE_DONE)
        return RoleHistoryFailure{RoleHistoryCode::database, sqlite3_extended_errcode(database)};
    return {};
}
}
inline RoleHistoryOutcome inspect_role_history(std::filesystem::path root) {
    namespace d = role_history_detail;
    auto role_root = root / "data/bunshin";
    std::error_code ec;
    auto data_status = std::filesystem::symlink_status(root / "data", ec);
    if (ec || !std::filesystem::is_directory(data_status))
        return RoleHistoryFailure{RoleHistoryCode::database, ec.value()};
    auto role_status = std::filesystem::symlink_status(role_root, ec);
    if (ec || !std::filesystem::is_directory(role_status))
        return RoleHistoryFailure{RoleHistoryCode::database, ec.value()};
    auto path = role_root / "bunshin.sqlite3";
    auto db_status = std::filesystem::symlink_status(path, ec);
    if (ec || !std::filesystem::is_regular_file(db_status))
        return RoleHistoryFailure{RoleHistoryCode::database, ec.value()};
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return RoleHistoryFailure{RoleHistoryCode::database, code};
    if (code = sqlite3_busy_timeout(raw, 5000); code != SQLITE_OK)
        return RoleHistoryFailure{RoleHistoryCode::database, code};
    if (code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return RoleHistoryFailure{RoleHistoryCode::database, code};
    // All callbacks are synchronous SQLite row consumers. Keep their
    // scratch state and the unpublished result in the same owner.
    struct Scan {
        std::filesystem::path root, role_root;
        std::string prefix, version;
        RoleHistoryReceipt out;
        std::set<std::tuple<std::string, std::uint64_t, pid_t>> exact_leases;
        std::optional<security::fernet::Key> key;
        RoleHistoryOutcome run(sqlite3* raw) {
            // Only known, explicitly supported schema rosters are observed.

            if (auto fault = d::rows(
                    raw,
                    "SELECT name FROM sqlite_schema WHERE type='table' AND name IN ('bunshin_schema_meta','bunshin_v2_schema_meta')",
                    [this](std::string table) -> std::optional<RoleHistoryFailure> {
                        if (!prefix.empty())
                            return RoleHistoryFailure{RoleHistoryCode::schema};
                        prefix.assign(table == "bunshin_schema_meta" ? "bunshin_" : "bunshin_v2_");
                        return {};
                    }))
                return *fault;
            if (prefix.empty())
                return RoleHistoryFailure{RoleHistoryCode::schema};

            if (auto fault =
                    d::rows(raw,
                            "SELECT schema_value FROM " + prefix +
                                "schema_meta WHERE schema_key='schema_version'",
                            [this](std::string value) -> std::optional<RoleHistoryFailure> {
                                if (!version.empty())
                                    return RoleHistoryFailure{RoleHistoryCode::schema};
                                version.assign(transfer::move(value));
                                return {};
                            }))
                return *fault;
            if (version != "29" && version != "30" && version != "31" && version != "32")
                return RoleHistoryFailure{RoleHistoryCode::schema};

            if (auto fault =
                    d::rows(raw,
                            "SELECT json_array(resource_key,fencing_token,metadata_json) FROM " +
                                prefix + "leases",
                            [this](std::string value) -> std::optional<RoleHistoryFailure> {
                                auto row = d::parse(value);
                                if (!row || !row->is_array() || row->size() != 3 ||
                                    !(*row)[0].is_string() || !(*row)[1].is_number_unsigned() ||
                                    !(*row)[2].is_string())
                                    return RoleHistoryFailure{RoleHistoryCode::schema};
                                auto metadata = d::parse((*row)[2].get_ref<std::string const&>());
                                if (!metadata || !metadata->is_object())
                                    return RoleHistoryFailure{RoleHistoryCode::schema};
                                auto group = d::field(&*metadata, "process_group_id");
                                if (!group || group->is_null() || *group == 0)
                                    return {};
                                auto number = d::positive(&*metadata, "process_group_id");
                                if (!number || *number > static_cast<std::uint64_t>(
                                                             std::numeric_limits<pid_t>::max()))
                                    return RoleHistoryFailure{RoleHistoryCode::schema};
                                auto birth = d::text(&*metadata, "process_group_birth");
                                auto id = static_cast<pid_t>(*number);
                                out.groups.push_back({id, birth.value_or("")});
                                if (birth && !birth->empty())
                                    exact_leases.emplace((*row)[0].get<std::string>(),
                                                         (*row)[1].get<std::uint64_t>(), id);
                                return {};
                            }))
                return *fault;

            if (auto fault = d::checkpoint_rows(
                    raw, "SELECT session_id,envelope_json FROM " + prefix + "role_checkpoint_heads",
                    [this](std::string session,
                           std::string value) -> std::optional<RoleHistoryFailure> {
                        auto admitted = d::auth::decode_envelope(value);
                        auto* envelope = std::get_if<d::auth::PublicEnvelope>(&admitted);
                        if (!envelope || envelope->identity[0] != session)
                            return RoleHistoryFailure{RoleHistoryCode::envelope};
                        if (!key) {
                            auto derived = d::checkpoint_key(root.string());
                            if (auto* failure = std::get_if<RoleHistoryFailure>(&derived))
                                return *failure;
                            key.emplace(std::get<security::fernet::Key>(transfer::move(derived)));
                        }
                        return d::checkpoint_bindings(
                            std::get<d::auth::PublicEnvelope>(transfer::move(admitted)), &*key,
                            &out);
                    }))
                return *fault;
            if (auto fault =
                    d::rows(raw,
                            "SELECT execution_spec_json FROM " + prefix +
                                "role_assignments WHERE state NOT IN ('settled','cancelled')",
                            [this](std::string value) -> std::optional<RoleHistoryFailure> {
                                auto spec = d::parse(value);
                                if (!spec)
                                    return RoleHistoryFailure{RoleHistoryCode::schema};
                                d::endpoint_refs(&*spec, &out.bindings);
                                ++out.assignments;
                                return {};
                            }))
                return *fault;
            if (auto fault = d::rows(
                    raw,
                    "SELECT json_array(lease_resource_key,fencing_token,process_group_id) FROM " +
                        prefix + "role_attempts WHERE process_group_id != 0",
                    [this](std::string value) -> std::optional<RoleHistoryFailure> {
                        auto row = d::parse(value);
                        if (!row || !row->is_array() || row->size() != 3 ||
                            !(*row)[0].is_string() || !(*row)[1].is_number_unsigned() ||
                            !(*row)[2].is_number_unsigned())
                            return RoleHistoryFailure{RoleHistoryCode::schema};
                        auto group = (*row)[2].get<std::uint64_t>();
                        if (!group ||
                            group > static_cast<std::uint64_t>(std::numeric_limits<pid_t>::max()))
                            return RoleHistoryFailure{RoleHistoryCode::schema};
                        auto id = static_cast<pid_t>(group);
                        if (!exact_leases.contains(
                                {(*row)[0].get<std::string>(), (*row)[1].get<std::uint64_t>(), id}))
                            out.groups.push_back({id, ""});
                        return {};
                    }))
                return *fault;
            if (auto fault = d::rows(
                    raw,
                    "SELECT t.prompt_pack_ref_json FROM " + prefix + "role_attempts t JOIN " +
                        prefix +
                        "role_assignments a ON a.assignment_id=t.assignment_id WHERE a.state NOT IN ('settled','cancelled')",
                    [this](std::string value) -> std::optional<RoleHistoryFailure> {
                        auto ref = d::parse(value);
                        if (!ref)
                            return RoleHistoryFailure{RoleHistoryCode::artifact};
                        return d::artifact_bindings(role_root, *transfer::move(ref), &out);
                    }))
                return *fault;
            if (auto code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr);
                code != SQLITE_OK)
                return RoleHistoryFailure{RoleHistoryCode::database, code};
            return std::exchange(out, {});
        }
    };
    return Scan{transfer::move(root), transfer::move(role_root), {}, {}, {}, {}, {}}.run(raw);
}
}
