#include <utility>
#include "recovery_endpoint.hpp"
#include "endpoint_configuration.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include "pal_native/archive_calendar.hpp"
#include "pal_native/utf8_validate.hpp"
#include <algorithm>
#include <filesystem>

namespace pal::native_v1::channel {
namespace {
using Stage = RecoveryConfigStage;
using Extent = RecoveryConfigExtent;
using Result = RecoveryConfigResult;
class Store {
    sqlite::Database db_;

  public:
    explicit Store(sqlite::Database db) : db_(transfer::move(db)) {}
    RecoveryConfigFailure failure(Stage stage, int code) const noexcept {
        RecoveryConfigFailure result{stage, code};
        if (!sqlite3_get_autocommit(db_.get())) {
            if (sqlite3_exec(db_.get(), "ROLLBACK", nullptr, nullptr, nullptr) != SQLITE_OK) {
                result.cleanup_code = sqlite3_extended_errcode(db_.get());
                result.extent = Extent::unknown;
            }
        } else if (stage == Stage::commit)
            result.extent = Extent::unknown;
        return result;
    }
    Result ensure(LocalSocketDeclaration value, std::string timestamp) {
        if (auto code = sqlite3_exec(db_.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
            code != SQLITE_OK)
            return failure(Stage::begin, sqlite3_extended_errcode(db_.get()));
        auto before = configuration::read(db_.get());
        if (auto* fault = std::get_if<configuration::Fault>(&before))
            return failure(Stage::inventory, fault->sqlite_code);
        auto expected = std::get<configuration::Inventory>(transfer::move(before));
        // First choice is the existing ID carrying the exact recovery binding.
        // Otherwise the reserved wizard ID may migrate its old socket path.
        {
            sqlite3_stmt* raw = nullptr;
            auto code = sqlite3_prepare_v2(
                db_.get(),
                "SELECT endpoint_id FROM channel_endpoints WHERE channel_kind='socket' AND binding_key=?1",
                -1, &raw, nullptr);
            sqlite::Statement select(raw);
            if (code != SQLITE_OK)
                return failure(Stage::inspect, code);
            if (code = sqlite::bind_text(select.get(), 1, value.binding); code != SQLITE_OK)
                return failure(Stage::inspect, code);
            code = sqlite3_step(select.get());
            if (code == SQLITE_ROW) {
                auto found = sqlite::column_text(select.get(), 0);
                if (!found.valid || !found.value || !configuration::valid_identity(*found.value))
                    return failure(Stage::identity, 0);
                value.endpoint.assign(*transfer::move(found).value);
                if (code = sqlite3_step(select.get()); code != SQLITE_DONE)
                    return failure(Stage::identity, code);
            } else if (code != SQLITE_DONE)
                return failure(Stage::inspect, code);
        }
        if (value.endpoint.empty()) {
            value.endpoint.assign("socket_default");
            sqlite3_stmt* raw = nullptr;
            auto code = sqlite3_prepare_v2(
                db_.get(),
                "SELECT channel_kind FROM channel_endpoints WHERE endpoint_id='socket_default'", -1,
                &raw, nullptr);
            sqlite::Statement existing(raw);
            if (code != SQLITE_OK)
                return failure(Stage::inspect, code);
            code = sqlite3_step(existing.get());
            if (code == SQLITE_ROW) {
                auto kind = sqlite::column_text(existing.get(), 0);
                if (!kind.valid || kind.value != "socket")
                    return failure(Stage::identity, 0);
                if (code = sqlite3_step(existing.get()); code != SQLITE_DONE)
                    return failure(Stage::identity, code);
            } else if (code != SQLITE_DONE)
                return failure(Stage::inspect, code);
        }
        auto changes = sqlite3_total_changes(db_.get());
        {
            // Match default_channel_endpoints + upsert from the portable wizard.
            // Update only that declared subset; preserve existing ancillary
            // presentation settings, creation time, and every unrelated row.
            constexpr char sql[] =
                "INSERT INTO channel_endpoints(endpoint_id,channel_kind,binding_key,enabled,max_message_chars,preferred_parse_mode,"
                "segment_by_default,preserve_code_blocks,supports_typing,supports_receipt_marker,supports_message_edit,"
                "binding_metadata,send_policy_blob,created_at,updated_at,detached_at)"
                " VALUES(?1,'socket',?2,1,NULL,NULL,0,1,0,0,0,'{}','{}',?3,?3,NULL)"
                " ON CONFLICT(endpoint_id) DO UPDATE SET channel_kind='socket',binding_key=excluded.binding_key,enabled=1,"
                "detached_at=NULL,supports_typing=0,supports_receipt_marker=0,binding_metadata='{}',send_policy_blob='{}',updated_at=excluded.updated_at";
            sqlite3_stmt* raw = nullptr;
            auto code = sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr);
            sqlite::Statement write(raw);
            if (code != SQLITE_OK)
                return failure(Stage::write, code);
            if (code = sqlite::bind_text(write.get(), 1, value.endpoint); code != SQLITE_OK)
                return failure(Stage::write, code);
            if (code = sqlite::bind_text(write.get(), 2, value.binding); code != SQLITE_OK)
                return failure(Stage::write, code);
            if (code = sqlite::bind_text(write.get(), 3, timestamp); code != SQLITE_OK)
                return failure(Stage::write, code);
            if (code = sqlite3_step(write.get());
                code != SQLITE_DONE || sqlite3_changes(db_.get()) != 1)
                return failure(Stage::write, code);
        }
        // The actual write may not broaden the change through triggers.
        if (sqlite3_total_changes(db_.get()) - changes != 1)
            return failure(Stage::inventory, SQLITE_MISMATCH);
        // Verify the exact recovery fields affected by the upsert, not just
        // sqlite3_changes. No provider-private field of other rows is read.
        {
            sqlite3_stmt* raw = nullptr;
            auto code = sqlite3_prepare_v2(
                db_.get(),
                "SELECT channel_kind,binding_key,enabled,detached_at,supports_typing,supports_receipt_marker,binding_metadata,send_policy_blob,updated_at "
                "FROM channel_endpoints WHERE endpoint_id=?1",
                -1, &raw, nullptr);
            sqlite::Statement query(raw);
            if (code != SQLITE_OK)
                return failure(Stage::inventory, code);
            if (code = sqlite::bind_text(raw, 1, value.endpoint); code != SQLITE_OK)
                return failure(Stage::inventory, code);
            if (code = sqlite3_step(raw); code != SQLITE_ROW)
                return failure(Stage::inventory, code);
            auto kind = sqlite::column_text(raw, 0), binding = sqlite::column_text(raw, 1),
                 metadata = sqlite::column_text(raw, 6), policy = sqlite::column_text(raw, 7),
                 stamp = sqlite::column_text(raw, 8);
            auto exact_integer = [raw](int index, int expected) {
                return sqlite3_column_type(raw, index) == SQLITE_INTEGER &&
                       sqlite3_column_int64(raw, index) == expected;
            };
            if (!kind.valid || kind.value != "socket" || !binding.valid ||
                binding.value != value.binding || !exact_integer(2, 1) ||
                sqlite3_column_type(raw, 3) != SQLITE_NULL || !exact_integer(4, 0) ||
                !exact_integer(5, 0) || !metadata.valid || metadata.value != "{}" ||
                !policy.valid || policy.value != "{}" || !stamp.valid || stamp.value != timestamp ||
                sqlite3_step(raw) != SQLITE_DONE)
                return failure(Stage::inventory, SQLITE_MISMATCH);
        }
        auto after = configuration::read(db_.get());
        if (auto* fault = std::get_if<configuration::Fault>(&after))
            return failure(Stage::inventory, fault->sqlite_code);
        auto observed = std::get<configuration::Inventory>(transfer::move(after));
        auto found = std::ranges::find(expected, value.endpoint, &configuration::Endpoint::id);
        if (found == expected.end())
            expected.push_back({value.endpoint, "socket", true, false});
        else {
            found->kind.assign("socket");
            found->enabled = true;
            found->detached = false;
        }
        std::ranges::sort(expected, {}, &configuration::Endpoint::id);
        if (expected != observed)
            return failure(Stage::inventory, SQLITE_MISMATCH);
        value.unmounted = 0;
        for (auto row = observed.begin(); row != observed.end(); ++row)
            if (row->id != value.endpoint && row->enabled && !row->detached)
                ++value.unmounted;
        if (auto code = sqlite3_exec(db_.get(), "COMMIT", nullptr, nullptr, nullptr);
            code != SQLITE_OK)
            return failure(Stage::commit, sqlite3_extended_errcode(db_.get()));
        return value;
    }
};
}
RecoveryConfigResult ensure_recovery_endpoint(std::string root) {
    std::error_code ec;
    auto canonical = std::filesystem::canonical(root, ec).string();
    if (ec || root.empty() || root != canonical)
        return RecoveryConfigFailure{Stage::root};
    auto clock = persistence::archive_calendar::now();
    if (!clock)
        return RecoveryConfigFailure{Stage::clock};
    sqlite3* raw = nullptr;
    auto code = sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw,
                                SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW,
                                nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return RecoveryConfigFailure{Stage::open, code};
    if (code = sqlite3_busy_timeout(db.get(), 0); code != SQLITE_OK)
        return RecoveryConfigFailure{Stage::open, code};
    if (code = sqlite3_exec(db.get(), "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
        code != SQLITE_OK)
        return RecoveryConfigFailure{Stage::open, code};
    auto binding = root + "/pal.sock";
    Store store(transfer::move(db));
    return store.ensure({transfer::move(root), {}, transfer::move(binding)},
                        std::exchange(clock->recorded_at, {}));
}
}
