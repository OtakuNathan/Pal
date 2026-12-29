#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "io.hpp"
#include "background_inbox.hpp"
#include "history_patch.hpp"
#include "memory_checkpoint_value.hpp"
#include <variant>
#define SM_DEF "journal_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::persistence {
namespace snapshot_retirement {
class Plan;
struct Settlement;
}
struct JournalMachine final : jacquard::ResidentJournalPhase::Machine<JournalMachine> {
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(JournalMachine::validate_rulebook());
struct PackedValue {
    Bytes bytes;
};
// The selected checkpoint coordinator contributes scoped module payloads
// and one identity value. Only the journal owner authors the snapshot map.
struct SnapshotIdentityValue {
    std::string logical_coroutine_id, workflow_id, stage_key;
    std::uint64_t sequence{}, producer_fencing_token{};
    std::string runtime_spec_hash;
};
struct ModuleContribution {
    std::string module_id, schema_version;
    PackedValue payload;
};
struct SnapshotShellQuery {
    SnapshotIdentityValue identity;
    std::vector<ModuleContribution> modules;
};
using HistoryShellValue = std::variant<PackedValue, SnapshotShellQuery>;
inline Outcome<Json> decode_history_shell(HistoryShellValue input) {
    if (std::holds_alternative<PackedValue>(input))
        return decode_value(std::get<PackedValue>(transfer::move(input)).bytes);
    auto query = std::get<SnapshotShellQuery>(transfer::move(input));
    auto* id = &query.identity;
    Json shell = {{"schema_version", "1"},
                  {"logical_coroutine_id", std::exchange(id->logical_coroutine_id, {})},
                  {"workflow_id", std::exchange(id->workflow_id, {})},
                  {"stage_key", std::exchange(id->stage_key, {})},
                  {"sequence", id->sequence},
                  {"producer_fencing_token", id->producer_fencing_token},
                  {"runtime_spec_hash", std::exchange(id->runtime_spec_hash, {})},
                  {"modules", Json::object()}};
    auto* modules = &shell["modules"];
    std::size_t payload_bytes = 0;
    for (auto part = query.modules.cbegin(); part != query.modules.cend(); ++part) {
        if (!snapshot_identity_text(part->module_id) ||
            !snapshot_identity_text(part->schema_version) || modules->contains(part->module_id) ||
            part->payload.bytes.empty())
            return {{Code::invalid}};
        if (part->payload.bytes.size() > max_record - payload_bytes)
            return {{Code::overflow}};
        payload_bytes += part->payload.bytes.size();
        modules->emplace(part->module_id, Json{{"schema_version", part->schema_version},
                                               {"payload", Json::object()}});
    }
    if (!identity(&shell, false))
        return {{Code::invalid}};
    // Account for the full original packed-value bound without serializing
    // any contributed body twice. Each placeholder is an empty map (1 byte).
    auto header = encode_snapshot(&shell);
    if (!header.failure.ok())
        return {header.failure};
    if (header.value.size() < query.modules.size() ||
        payload_bytes > max_record - (header.value.size() - query.modules.size()))
        return {{Code::overflow}};
    for (auto part = query.modules.begin(); part != query.modules.end(); ++part) {
        auto payload = decode_value(std::exchange(part->payload.bytes, {}));
        if (!payload.failure.ok())
            return payload;
        if (!payload.value.is_object())
            return {{Code::invalid}};
        (*modules)[part->module_id]["payload"].swap(payload.value);
    }
    // The per-module parser bounds standalone DTOs. Also enforce the
    // aggregate node/depth/UTF-8 invariant of the original whole value.
    if (!plain_json(&shell))
        return {{Code::invalid}};
    return {{}, transfer::move(shell)};
}
// Only the history payload argument accepts a detached native capture.
// Shells and ordinary snapshots retain their distinct packed value contract.
struct HistoryPackedValue {
    PackedValue packed;
};
inline PackedValue read_checkpoint_payload(HistoryPackedValue value) {
    return transfer::move(value).packed;
}
struct Reply {
    Failure failure{};
    std::uint64_t sequence = 0, last_bytes = 0;
    std::string runtime_spec_hash{};
    bool changed = false;
    Bytes snapshot{};
    background::Acknowledgement inbox{};
};
template <class Sync = HeadSync> class JournalOwner {
    std::string root_;
    Key key_;
    JournalMachine phase_;
    std::optional<Failure> fault_;
    std::optional<Head> cursor_;
    std::optional<Fingerprint> stamp_;
    Json indexed_;
    std::optional<HistoryCursor> history_{std::in_place};
    bool read_only_;
    Reply reply() const {
        return reply({});
    }
    Reply reply(Failure failure) const {
        return reply(failure, false, 0, {});
    }
    Reply reply(Failure failure, bool changed, std::uint64_t bytes, Bytes snapshot) const {
        return {failure, cursor_ ? cursor_->sequence : 0,
                bytes,   cursor_ ? spec(&indexed_) : std::string{},
                changed, transfer::move(snapshot)};
    }
    Reply failed_read(Failure failure) {
        if (failure.code == Code::authentication || failure.code == Code::invalid ||
            failure.code == Code::io) {
            if (phase_.dispatch<JournalMachine::Event::Fault>())
                fault_.emplace(failure);
        }
        return reply(failure);
    }
    Failure verify_absent(int dir) const {
        if (cursor_)
            return {Code::authentication};
        auto generations = generation_exists(dir);
        if (!generations.failure.ok())
            return generations.failure;
        if (generations.value)
            return {Code::invalid};
        auto legacy = legacy_exists(dir);
        if (!legacy.failure.ok())
            return legacy.failure;
        return legacy.value ? Failure{Code::legacy_present} : Failure{};
    }
    Failure load(int dir, std::optional<Head> head) {
        if (phase_.state() == JournalMachine::State::Closed)
            return {Code::unavailable};
        std::optional<Loaded> loaded;
        if (head) {
            auto replayed = replay(dir, &key_, *head);
            if (!replayed.failure.ok())
                return replayed.failure;
            loaded.emplace(transfer::move(replayed).value);
        } else {
            auto absent = verify_absent(dir);
            if (!absent.ok())
                return absent;
            loaded.emplace();
        }
        if (!phase_.dispatch<JournalMachine::Event::Load>())
            return {Code::invalid};
        fault_.reset();
        if (head)
            cursor_.emplace(*head);
        else
            cursor_.reset();
        indexed_.swap(loaded->indexed);
        history_.emplace();
        stamp_.emplace(loaded->fingerprint);
        return {};
    }
    Failure verify_current(int dir, bool force) {
        if (!cursor_)
            return verify_absent(dir);
        auto name = log_name(cursor_->generation);
        Descriptor file(::pal::native_v1::posix::open_at(
            dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
        if (!file.valid())
            return io_failure();
        auto stamp = fingerprint(file.get(), cursor_->extent);
        if (!stamp.failure.ok())
            return stamp.failure;
        if (!force && stamp.value == *stamp_)
            return {};
        // An uncommitted tail, another writer, or unexpected file modification
        // must not be treated as a valid append cursor without authentication.
        auto restored = replay(dir, &key_, *cursor_);
        if (!restored.failure.ok())
            return restored.failure;
        if (restored.value.indexed != indexed_)
            return {Code::authentication};
        stamp_.emplace(restored.value.fingerprint);
        return {};
    }

    Outcome<Descriptor> save_directory(bool* rebase) {
        auto dir = directory(root_, true);
        if (!dir.failure.ok())
            return {dir.failure};
        auto head = read_head(dir.value.get(), &key_);
        if (!head.failure.ok())
            return {failed_read(head.failure).failure};
        if (phase_.state() == JournalMachine::State::Uncertain) {
            auto loaded = load(dir.value.get(), head.value);
            if (!loaded.ok())
                return {failed_read(loaded).failure};
            *rebase = true;
        } else if (phase_.state() == JournalMachine::State::Cold) {
            if (head.value)
                return {{Code::stale}};
            auto loaded = load(dir.value.get(), {});
            if (!loaded.ok())
                return {failed_read(loaded).failure};
        } else if (head.value != cursor_)
            return {{Code::stale}};
        auto verified = verify_current(dir.value.get(), *rebase);
        if (!verified.ok())
            return {failed_read(verified).failure};
        return dir;
    }
    struct Publication {
        Failure failure;
        std::uint64_t bytes = 0;
        bool applied = false;
    };
    Publication commit_record(int dir, Bytes encoded, bool base) {
        auto sequence = cursor_ ? cursor_->sequence + 1 : 1;
        auto result = publish<Sync>(dir, &key_, cursor_,
                                    Record{base ? RecordKind::base : RecordKind::delta, sequence,
                                           base ? 0 : sequence - 1, base ? Hash{} : cursor_->tail,
                                           transfer::move(encoded)},
                                    base);
        if (result.failure.extent == Extent::unknown) {
            history_.emplace();
            if (!phase_.dispatch<JournalMachine::Event::Unknown>())
                return {{Code::invalid, 0, Extent::unknown}};
            return {result.failure};
        }
        if (!result.failure.ok() && result.failure.extent != Extent::committed)
            return {result.failure};
        if (!phase_.dispatch<JournalMachine::Event::Commit>())
            return {{Code::invalid, 0, Extent::committed}};
        fault_.reset();
        cursor_.emplace(result.value.head);
        stamp_.emplace(result.value.fingerprint);
        return {result.failure, result.value.bytes, true};
    }

  public:
    JournalOwner(std::string root, Key key, bool read_only)
        : root_(transfer::move(root)), key_(transfer::move(key)), read_only_(read_only) {}
    [[nodiscard]] Reply read() {
        return read(SnapshotReadView::durable);
    }
    [[nodiscard]] Reply read(SnapshotReadView view) {
        auto dir = directory(root_, false);
        if (!dir.failure.ok())
            return failed_read(dir.failure);
        auto head = read_head(dir.value.get(), &key_);
        if (!head.failure.ok())
            return failed_read(head.failure);
        auto loaded = load(dir.value.get(), head.value);
        if (!loaded.ok())
            return failed_read(loaded);
        if (!cursor_)
            return reply();
        auto snapshot = restore_snapshot(indexed_, cursor_->sequence, view);
        if (!snapshot.failure.ok())
            return reply(snapshot.failure);
        auto packed = encode_snapshot(&snapshot.value);
        if (!packed.failure.ok())
            return reply(packed.failure);
        return reply({}, false, 0, transfer::move(packed).value);
    }
    [[nodiscard]] Reply save(PackedValue input, bool rebase) {
        if (read_only_ || phase_.state() == JournalMachine::State::Closed)
            return reply({Code::unavailable});
        if (phase_.state() == JournalMachine::State::Faulted)
            return reply(*fault_);
        auto value = decode_value(transfer::move(input).bytes);
        if (!value.failure.ok())
            return reply(value.failure);
        auto candidate = index_snapshot(transfer::move(value).value);
        if (!candidate.failure.ok())
            return reply(candidate.failure);
        auto dir = save_directory(&rebase);
        if (!dir.failure.ok())
            return reply(dir.failure);
        // This call has no revision capture receipt; subsequent partial captures
        // must establish a fresh baseline even for a byte-identical full save.
        history_.emplace();
        if (cursor_ && cursor_->sequence == std::numeric_limits<std::uint64_t>::max())
            return reply({Code::overflow});
        if (cursor_ && !rebase && spec(&indexed_) != spec(&candidate.value))
            return reply({Code::invalid});
        bool base = rebase || !cursor_ || !same_object_keys(&indexed_, &candidate.value);
        auto payload = base ? Json{} : delta(&indexed_, &candidate.value);
        if (!base && payload.empty())
            return reply();
        auto encoded = encode_snapshot(base ? &candidate.value : &payload);
        if (!encoded.failure.ok())
            return reply(encoded.failure);
        auto publication = commit_record(dir.value.get(), transfer::move(encoded).value, base);
        if (publication.applied) {
            indexed_.swap(candidate.value);
            history_.emplace();
        }
        return reply(publication.failure, publication.applied, publication.bytes, {});
    }
    [[nodiscard]] Reply save_history(HistoryShellValue shell, PackedValue capture, bool rebase) {
        return save_history(transfer::move(shell), transfer::move(capture), rebase, {});
    }
    [[nodiscard]] Reply save_history(HistoryShellValue shell, PackedValue capture, bool rebase,
                                     std::optional<memory_metadata::WriteQuery> metadata) {
        if (read_only_ || phase_.state() == JournalMachine::State::Closed)
            return reply({Code::unavailable});
        if (phase_.state() == JournalMachine::State::Faulted)
            return reply(*fault_);
        auto raw = decode_history_shell(transfer::move(shell));
        if (!raw.failure.ok())
            return reply(raw.failure);
        if (metadata && !memory_metadata::attach_payload(&raw.value, *transfer::move(metadata)))
            return reply({Code::invalid});
        auto candidate = index_snapshot(transfer::move(raw).value);
        if (!candidate.failure.ok())
            return reply(candidate.failure);
        auto exported = decode_value(transfer::move(capture).bytes);
        if (!exported.failure.ok())
            return reply(exported.failure);
        // An uncertain publication invalidates the revision base. A stale
        // partial receipt must not consume the required authenticated recovery.
        if (phase_.state() == JournalMachine::State::Uncertain) {
            auto prior = exported.value.find("prior_table");
            if (prior == exported.value.end() || !unsigned_number(&*prior))
                return reply({Code::invalid});
            if (prior->get<std::uint64_t>())
                return reply({Code::stale});
        }
        auto dir = save_directory(&rebase);
        if (!dir.failure.ok())
            return reply(dir.failure);
        if (cursor_ && cursor_->sequence == std::numeric_limits<std::uint64_t>::max())
            return reply({Code::overflow});
        if (cursor_ && !rebase && spec(&indexed_) != spec(&candidate.value))
            return reply({Code::invalid});
        bool base = rebase || !cursor_ || !same_object_keys(&indexed_, &candidate.value);
        auto prepared =
            prepare_history(transfer::move(candidate).value, transfer::move(exported).value,
                            &indexed_, &*history_, base);
        if (!prepared.failure.ok())
            return reply(prepared.failure);
        auto patch = transfer::move(prepared).value;
        bool write_base = base || patch.force_base;
        if (!write_base && patch.operations.empty()) {
            // Tokens can change without observable bytes changing. The exact
            // acknowledged export cursor still advances on a validated no-op.
            history_.emplace(transfer::move(patch).cursor);
            return reply();
        }
        auto encoded = encode_snapshot(write_base ? &patch.shell : &patch.operations);
        if (!encoded.failure.ok())
            return reply(encoded.failure);
        reserve_history(&indexed_, &patch);
        auto publication =
            commit_record(dir.value.get(), transfer::move(encoded).value, write_base);
        if (publication.applied) {
            history_.emplace(std::exchange(patch.cursor, {}));
            install_history(&indexed_, &patch);
        }
        return reply(publication.failure, publication.applied, publication.bytes, {});
    }
    // A separately authorized operator reset may replace an invalid head
    // or log, but never treats its unauthenticated payload as a recovery point.
    // Old damaged artifacts are deliberately retained for offline diagnosis.
    [[nodiscard]] Reply reset(PackedValue input) {
        if (read_only_ || phase_.state() == JournalMachine::State::Closed)
            return reply({Code::unavailable});
        auto value = decode_value(transfer::move(input).bytes);
        if (!value.failure.ok())
            return reply(value.failure);
        auto candidate = index_snapshot(transfer::move(value).value);
        if (!candidate.failure.ok())
            return reply(candidate.failure);
        auto dir = directory(root_, true);
        if (!dir.failure.ok())
            return reply(dir.failure);
        auto head = read_head(dir.value.get(), &key_);
        if (!head.failure.ok() && head.failure.code != Code::invalid &&
            head.failure.code != Code::authentication)
            return reply(head.failure);
        if (head.failure.ok() && !head.value) {
            auto generations = generation_exists(dir.value.get());
            if (!generations.failure.ok())
                return reply(generations.failure);
            auto legacy = legacy_exists(dir.value.get());
            if (!legacy.failure.ok())
                return reply(legacy.failure);
            if (legacy.value && !generations.value && !cursor_)
                return reply({Code::legacy_present});
        }
        auto last = cursor_ ? cursor_->sequence : 0;
        if (head.failure.ok() && head.value)
            last = std::max(last, head.value->sequence);
        if (last == std::numeric_limits<std::uint64_t>::max())
            return reply({Code::overflow});
        auto packed = encode_snapshot(&candidate.value);
        if (!packed.failure.ok())
            return reply(packed.failure);
        auto result = publish<Sync>(
            dir.value.get(), &key_, {},
            Record{RecordKind::base, last + 1, 0, {}, transfer::move(packed).value}, true);
        if (result.failure.extent == Extent::unknown) {
            history_.emplace();
            if (!phase_.dispatch<JournalMachine::Event::ResetUnknown>())
                return reply({Code::invalid, 0, Extent::unknown});
            return reply(result.failure);
        }
        if (!result.failure.ok())
            return reply(result.failure);
        if (!phase_.dispatch<JournalMachine::Event::ResetCommit>())
            return reply({Code::invalid, 0, Extent::committed});
        fault_.reset();
        cursor_.emplace(result.value.head);
        stamp_.emplace(result.value.fingerprint);
        indexed_.swap(candidate.value);
        history_.emplace();
        return reply(result.failure, true, result.value.bytes, {});
    }
    // An archive effect may depend on exactly the last authenticated
    // checkpoint. Keep the existing shared core-directory fence alive
    // until that effect physically joins on the same storage lane.
    [[nodiscard]] Outcome<Descriptor> guard_checkpoint(std::uint64_t sequence) {
        if (phase_.state() != JournalMachine::State::Ready || !cursor_ || !sequence ||
            cursor_->sequence != sequence)
            return {{Code::stale}};
        auto dir = directory(root_, false);
        if (!dir.failure.ok())
            return dir;
        if (!dir.value.valid())
            return {{Code::stale}};
        auto head = read_head(dir.value.get(), &key_);
        if (!head.failure.ok())
            return {head.failure};
        if (head.value != cursor_)
            return {{Code::stale}};
        auto verified = verify_current(dir.value.get(), false);
        if (!verified.ok())
            return {verified};
        return dir;
    }
    // Narrow durable-debt transaction. Defined separately so ordinary
    // journal users do not depend on the snapshot physical I/O helpers.
    [[nodiscard]] snapshot_retirement::Settlement
    settle_snapshot_retirements(std::uint64_t, snapshot_retirement::Plan);
    [[nodiscard]] Reply inspect() const {
        return reply();
    }
    void close() noexcept {
        (void)phase_.dispatch<JournalMachine::Event::Close>();
    }
};
using Journal = JournalOwner<>;
}
