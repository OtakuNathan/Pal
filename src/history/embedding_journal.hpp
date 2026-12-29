#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "embedding_configuration.hpp"
#include "l3_inventory.hpp"
#define SM_DEF "embedding_migration_phase.inc"
#include <jacquard/machine.hpp>

namespace pal::native_v1::memory::embedding_journal {
namespace p = persistence;
namespace cfg = embedding_configuration;
using Json = ir::Json;
using Phase = jacquard::EmbeddingMigrationPhase;
using State = Phase::State;
using Event = Phase::Event;
enum class Operation {
    read,
    recover,
    start,
    candidate,
    pin,
    rebuild,
    progress,
    verify,
    published,
    finish,
    note
};
enum class Stage {
    complete,
    input,
    directory,
    read,
    record,
    stale,
    transition,
    evidence,
    backup,
    head,
    archive,
    cleanup
};
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, cleanup = 0;
    p::Extent extent = p::Extent::not_applied;
    std::string token{}, record{};
};
inline constexpr std::array<std::string_view, 6> states{
    "creating", "preparing_indexes", "reindexing", "publishing", "configuring", "completed"};
inline std::optional<State> phase(std::string_view name) {
    for (std::size_t i = 0; i < states.size(); ++i)
        if (name == states[i])
            return static_cast<State>(i);
    return {};
}
inline std::optional<State> transition(State state, Event event) {
    auto edges = Phase::edges();
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == state && edges[i].event == event)
            return edges[i].to;
    return {};
}
inline bool text(Json const* row, char const* key) {
    auto value = row->find(key);
    return value != row->end() && value->is_string() &&
           !value->get_ptr<const std::string*>()->empty();
}
inline bool optional_text(Json const* row, char const* key) {
    auto value = row->find(key);
    return value == row->end() || value->is_string();
}
inline std::optional<std::uint64_t> count(Json const* value) {
    if (value->is_number_unsigned())
        return value->get<std::uint64_t>();
    if (value->is_number_integer() && value->get<std::int64_t>() >= 0)
        return static_cast<std::uint64_t>(value->get<std::int64_t>());
    return {};
}
inline bool run_name(std::string_view name) {
    return name.size() == 32 && std::ranges::all_of(name, [](char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
           });
}
inline constexpr std::string_view verified =
    "documents_unchanged_vectors_complete_self_retrieval_checked";
struct Record {
    Json value;
    State state;
    std::string run, source;
    std::optional<std::string> candidate;
    std::uint64_t refreshed;
};
inline std::optional<Record> decode(std::string data) {
    if (!std::holds_alternative<ir::JsonObjectMembers>(ir::split_json_object_strict(data)))
        return {};
    auto parsed = ir::parse_json(data);
    auto* row = std::get_if<Json>(&parsed);
    if (!row || !row->is_object())
        return {};
    for (auto key :
         {"run_id", "stage", "source_generation", "config_before_digest", "config_target_digest"})
        if (!text(&*row, key))
            return {};
    for (auto key : {"candidate_generation", "patch", "target_identity", "refreshed"})
        if (!row->contains(key))
            return {};
    auto run = (*row)["run_id"].get<std::string>(),
         source = (*row)["source_generation"].get<std::string>();
    auto state = phase((*row)["stage"].get<std::string>());
    auto refreshed = count(&((*row)["refreshed"]));
    if (!run_name(run) || !l3_inventory::detail::generation_name(source) || !state || !refreshed ||
        !cfg::valid_digest(*(*row)["config_before_digest"].get_ptr<std::string const*>()) ||
        !cfg::valid_digest(*(*row)["config_target_digest"].get_ptr<std::string const*>()))
        return {};
    std::optional<std::string> candidate;
    auto const* candidate_value = &(*row)["candidate_generation"];
    if (!candidate_value->is_null()) {
        if (!candidate_value->is_string())
            return {};
        candidate.emplace(candidate_value->get<std::string>());
        if (!l3_inventory::detail::generation_name(*candidate) || *candidate == source)
            return {};
    }
    if ((*state == State::Creating) == candidate.has_value())
        return {};
    auto const* patch = &(*row)["patch"];
    if (!patch->is_object() || (!patch->empty() && !cfg::decode(patch->dump())))
        return {};
    if (patch->empty() && (*row)["config_before_digest"] != (*row)["config_target_digest"])
        return {};
    auto const* target = &(*row)["target_identity"];
    if (!target->is_object())
        return {};
    for (auto key :
         {"provider_id", "model_name", "text_processing_version", "configuration_fingerprint"})
        if (!text(target, key))
            return {};
    auto revision = target->find("model_revision");
    if (revision == target->end() || (!revision->is_null() && !revision->is_string()))
        return {};
    if (row->contains("remote_only") && !(*row)["remote_only"].is_boolean())
        return {};
    for (auto key : {"model_digest", "error", "verification", "config_after_digest"})
        if (!optional_text(&*row, key))
            return {};
    if (row->contains("model_digest") && !text(&*row, "model_digest"))
        return {};
    if (row->contains("inventory") && !(*row)["inventory"].is_object())
        return {};
    if (*state >= State::Publishing &&
        (!row->contains("verification") || (*row)["verification"] != verified))
        return {};
    if (*state == State::Completed &&
        (!row->contains("config_after_digest") ||
         (*row)["config_after_digest"] != (*row)["config_target_digest"]))
        return {};
    Record record{
        {},        *state, transfer::move(run), transfer::move(source), transfer::move(candidate),
        *refreshed};
    wire_json::replace(&record.value, std::get<Json>(transfer::move(parsed)));
    return record;
}
inline bool equivalent_field(Json const* a, Json const* b, std::string_view key) {
    auto left = a->find(key), right = b->find(key);
    return left == a->end() ? right == b->end() : right != b->end() && *left == *right;
}
inline bool allowed(Record const* prior, Record const* next, Event event) {
    auto destination = transition(prior->state, event);
    if (!destination || *destination != next->state || prior->run != next->run ||
        prior->source != next->source)
        return false;
    if (event == Event::Candidate) {
        if (prior->candidate || !next->candidate)
            return false;
    } else if (prior->candidate != next->candidate)
        return false;
    if (event == Event::Pin &&
        (prior->value.contains("model_digest") || !next->value.contains("model_digest") ||
         next->refreshed || next->value.contains("inventory")))
        return false;
    if (event == Event::Progress && next->refreshed < prior->refreshed)
        return false;
    if (event == Event::Note && prior->value.value("remote_only", false) &&
        !next->value.value("remote_only", false))
        return false;
    auto mutable_field = [event](std::string_view key) {
        if (key == "stage")
            return true;
        switch (event) {
        case Event::Candidate:
            return key == "candidate_generation";
        case Event::Pin:
            return key == "model_digest" || key == "refreshed" || key == "inventory";
        case Event::Progress:
            return key == "refreshed" || key == "inventory";
        case Event::Verify:
            return key == "verification";
        case Event::Finish:
            return key == "config_after_digest" || key == "error";
        case Event::Note:
            return key == "error" || key == "remote_only";
        default:
            return false;
        }
    };
    for (auto it = prior->value.begin(); it != prior->value.end(); ++it)
        if (!mutable_field(it.key()) && !equivalent_field(&prior->value, &next->value, it.key()))
            return false;
    for (auto it = next->value.begin(); it != next->value.end(); ++it)
        if (!mutable_field(it.key()) && !equivalent_field(&prior->value, &next->value, it.key()))
            return false;
    return true;
}
inline constexpr char head_name[] = "embedding-migration.json";
inline constexpr char archive_name[] = "embedding-migrations";
struct File {
    std::string bytes, token;
    bool present = false;
};
inline std::variant<File, Receipt> read_file(int directory, std::string name) {
    constexpr std::size_t limit = 16 * 1024 * 1024;
    p::Descriptor descriptor(::pal::native_v1::posix::open_at(
        directory, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!descriptor.valid())
        return errno == ENOENT ? std::variant<File, Receipt>(File{})
                               : std::variant<File, Receipt>(Receipt{Stage::read, errno});
    auto stamp = p::fingerprint(descriptor.get(), 0);
    if (!stamp.failure.ok() || stamp.value.size > limit)
        return Receipt{Stage::read, stamp.failure.ok() ? EFBIG : stamp.failure.system};
    std::string bytes(stamp.value.size, '\0');
    auto raw = std::as_writable_bytes(std::span(bytes));
    if (!p::read_bytes(descriptor.get(), raw))
        return Receipt{Stage::read, errno};
    auto after = p::fingerprint(descriptor.get(), 0);
    if (!after.failure.ok() || after.value != stamp.value ||
        !l3_inventory::detail::same_entry(directory, name.c_str(), descriptor.get()))
        return Receipt{Stage::stale, ESTALE};
    if (auto error = descriptor.close())
        return Receipt{Stage::cleanup, error};
    auto token = cfg::digest(bytes);
    if (!token)
        return Receipt{Stage::read};
    return File{transfer::move(bytes), *transfer::move(token), true};
}
inline p::Failure write_file(int directory, std::string name, std::string_view bytes,
                             bool exclusive) {
    if (bytes.size() > 16 * 1024 * 1024)
        return {p::Code::overflow};
    auto nonce = p::random_hash();
    if (!nonce.failure.ok())
        return nonce.failure;
    auto temporary = ".embedding-record-" + p::hex(nonce.value);
    auto output_name = exclusive ? name : temporary;
    p::Descriptor output(::pal::native_v1::posix::open_at(
        directory, output_name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
        0600));
    if (!output.valid())
        return p::io_failure();
    std::optional<p::Failure> failure;
    auto raw = std::as_bytes(std::span(bytes));
    if (!p::write_bytes(output.get(), raw, 0) || ::fsync(output.get()) != 0)
        failure.emplace(p::io_failure());
    if (auto error = output.close(); error && !failure)
        failure.emplace(p::io_failure(error));
    if (!failure && !exclusive &&
        ::renameat(directory, temporary.c_str(), directory, name.c_str()) != 0)
        failure.emplace(p::io_failure());
    if (failure) {
        if (::unlinkat(directory, output_name.c_str(), 0) != 0)
            failure->cleanup = errno;
        return *failure;
    }
    if (::fsync(directory) != 0)
        return {p::Code::uncertain, errno, p::Extent::unknown};
    return {p::Code::ok, 0, p::Extent::committed};
}
inline Receipt failed(Stage stage, p::Failure error, p::Extent extent) {
    return {stage, error.system, error.cleanup, extent};
}
inline Receipt failed(Stage stage, p::Failure error) {
    return failed(transfer::move(stage), transfer::move(error), p::Extent::not_applied);
}

inline bool current_is(std::string root, int memory_dir, std::string expected,
                       std::optional<std::string> unpublished) {
    auto file = l3_inventory::detail::regular(memory_dir, "archive.sqlite3");
    if (!file.valid())
        return false;
    auto opened = l3_inventory::detail::open_read(root + "/memory/archive.sqlite3",
                                                  l3_inventory::Stage::catalogue);
    auto* db = std::get_if<sqlite::Database>(&opened);
    if (!db || !l3_inventory::detail::same_entry(memory_dir, "archive.sqlite3", file.get()))
        return false;
    auto current = l3_inventory::detail::committed(db->get());
    auto* actual = std::get_if<std::string>(&current);
    if (!actual || *actual != expected)
        return false;
    if (!unpublished)
        return true;
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(
        db->get(),
        "SELECT 1 FROM generations WHERE generation_id=?1 AND published_at IS NULL AND retired_at IS NULL AND collected=0",
        -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK || sqlite::bind_text(raw, 1, *unpublished) != SQLITE_OK ||
        sqlite3_step(raw) != SQLITE_ROW || sqlite3_step(raw) != SQLITE_DONE)
        return false;
    auto generations = p::open_child(memory_dir, "generations", false);
    if (!generations.failure.ok() || !generations.value.valid())
        return false;
    auto candidate = p::open_child(generations.value.get(), unpublished->c_str(), false);
    if (!candidate.failure.ok() || !candidate.value.valid())
        return false;
    return l3_inventory::detail::regular(candidate.value.get(), "memory.sqlite3").valid();
}
inline Receipt reconcile(int directory, std::string name, std::string_view token,
                         std::string_view bytes) {
    auto mirror = read_file(directory, name);
    if (auto* error = std::get_if<Receipt>(&mirror)) {
        error->stage = Stage::archive;
        return std::get<Receipt>(transfer::move(mirror));
    }
    if (auto* existing = &std::get<File>(mirror); existing->present && existing->token == token)
        return ::fsync(directory) == 0 ? Receipt{} : Receipt{Stage::archive, errno};
    auto result = write_file(directory, transfer::move(name), bytes, false);
    return result.ok() ? Receipt{} : failed(Stage::archive, result);
}
inline Receipt check_backup(int directory, Record const* record) {
    auto opened = read_file(directory, record->run + ".config-before.toml");
    if (auto* error = std::get_if<Receipt>(&opened)) {
        error->stage = Stage::backup;
        return std::get<Receipt>(transfer::move(opened));
    }
    auto* file = &std::get<File>(opened);
    if (!file->present ||
        file->token != *record->value["config_before_digest"].get_ptr<std::string const*>())
        return {Stage::backup};
    return {};
}
inline Receipt check_mirror(int directory, Record const* record, std::string_view token) {
    auto opened = read_file(directory, record->run + ".json");
    if (auto* error = std::get_if<Receipt>(&opened)) {
        error->stage = Stage::archive;
        return std::get<Receipt>(transfer::move(opened));
    }
    auto* file = &std::get<File>(opened);
    if (!file->present || file->token != token)
        return {Stage::archive};
    return {};
}
inline Receipt run(std::string root, Operation op, std::string expected, std::string proposed) {
    if (root.empty() || root.find('\0') != root.npos || op > Operation::note)
        return {Stage::input};
    p::Descriptor directory(::pal::native_v1::posix::open_file(
        root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!directory.valid())
        return {Stage::directory, errno};
    auto memory = p::open_child(directory.get(), "memory", false);
    if (!memory.failure.ok() || !memory.value.valid())
        return failed(Stage::directory, memory.failure);
    auto loaded = read_file(memory.value.get(), head_name);
    if (std::holds_alternative<Receipt>(loaded))
        return std::get<Receipt>(transfer::move(loaded));
    auto head = std::get<File>(transfer::move(loaded));
    auto prior = head.present ? decode(head.bytes) : std::optional<Record>{};
    if (head.present && !prior)
        return {Stage::record};
    if (op == Operation::read && expected.empty() && proposed.empty())
        return {Stage::complete,
                0,
                0,
                p::Extent::not_applied,
                std::exchange(head.token, {}),
                std::exchange(head.bytes, {})};
    if (op == Operation::recover) {
        if (!expected.empty() || !proposed.empty())
            return {Stage::input};
        if (!prior)
            return {};
        auto archive = p::open_child(memory.value.get(), archive_name, false);
        if (!archive.failure.ok() || !archive.value.valid())
            return failed(Stage::directory, archive.failure);
        if (auto backup = check_backup(archive.value.get(), &*prior);
            backup.stage != Stage::complete)
            return backup;
        // A previous rename could have returned an unknown directory-sync
        // extent. Re-establish durable head and mirror before effects resume.
        if (::fsync(memory.value.get()) != 0)
            return {Stage::head, errno, 0, p::Extent::unknown};
        auto repaired =
            reconcile(archive.value.get(), prior->run + ".json", head.token, head.bytes);
        if (repaired.stage != Stage::complete)
            return repaired;
        return {Stage::complete,
                0,
                0,
                p::Extent::not_applied,
                std::exchange(head.token, {}),
                std::exchange(head.bytes, {})};
    }
    if (op < Operation::start || expected != head.token)
        return {Stage::stale};
    auto next = decode(transfer::move(proposed));
    if (!next)
        return {Stage::record};
    auto archive = p::open_child(memory.value.get(), archive_name, op == Operation::start);
    if (!archive.failure.ok() || !archive.value.valid())
        return failed(Stage::directory, archive.failure);
    if (prior) {
        if (auto backup = check_backup(archive.value.get(), &*prior);
            backup.stage != Stage::complete)
            return backup;
        if (auto mirror = check_mirror(archive.value.get(), &*prior, head.token);
            mirror.stage != Stage::complete)
            return mirror;
    }
    if (op == Operation::start) {
        if ((prior && (prior->state != State::Completed || prior->run == next->run)) ||
            next->state != State::Creating || next->refreshed ||
            next->value.contains("model_digest") || next->value.contains("inventory") ||
            next->value.contains("verification") || next->value.contains("config_after_digest"))
            return {Stage::transition};
        if (!current_is(root, memory.value.get(), next->source, {}))
            return {Stage::evidence};
        auto source = cfg::read(directory.get());
        auto* config = std::get_if<cfg::Source>(&source);
        if (!config)
            return {Stage::backup};
        auto hash = cfg::digest(config->text);
        if (!hash || *hash != *next->value["config_before_digest"].get_ptr<std::string const*>() ||
            !cfg::unchanged(directory.get(), &*config))
            return {Stage::evidence};
        if (!next->value["patch"].empty()) {
            auto edits = cfg::decode(next->value["patch"].dump());
            if (!edits)
                return {Stage::record};
            auto plan = cfg::prepare(config->text, *transfer::move(edits));
            auto* prepared = std::get_if<cfg::Prepared>(&plan);
            if (!prepared || prepared->target !=
                                 *next->value["config_target_digest"].get_ptr<std::string const*>())
                return {Stage::evidence};
        }
        auto result =
            write_file(archive.value.get(), next->run + ".config-before.toml", config->text, true);
        if (!result.ok())
            return failed(Stage::backup, result);
    } else {
        if (!prior)
            return {Stage::transition};
        auto event = static_cast<Event>(static_cast<unsigned>(op) -
                                        static_cast<unsigned>(Operation::candidate));
        if (!allowed(&*prior, &*next, event))
            return {Stage::transition};
        if (event != Event::Note) {
            bool publication = event == Event::Published || event == Event::Finish;
            auto generation =
                publication ? next->candidate : std::optional<std::string>(next->source);
            if (!generation || !current_is(root, memory.value.get(), *generation,
                                           publication ? std::nullopt : next->candidate))
                return {Stage::evidence};
            if (event == Event::Finish) {
                auto source = cfg::read(directory.get());
                auto* config = std::get_if<cfg::Source>(&source);
                auto hash = config ? cfg::digest(config->text) : std::nullopt;
                if (!hash ||
                    *hash != *next->value["config_target_digest"].get_ptr<std::string const*>() ||
                    !cfg::unchanged(directory.get(), &*config))
                    return {Stage::evidence};
            }
        }
    }
    File updated{next->value.dump(2) + "\n", {}, true};
    auto token = cfg::digest(updated.bytes);
    if (!token)
        return {Stage::record};
    updated.token.assign(*transfer::move(token));
    auto result = write_file(memory.value.get(), head_name, updated.bytes, false);
    if (!result.ok())
        return failed(Stage::head, result, result.extent);
    auto mirror = reconcile(archive.value.get(), next->run + ".json", updated.token, updated.bytes);
    if (mirror.stage != Stage::complete) {
        mirror.extent = p::Extent::committed;
        return mirror;
    }
    return {Stage::complete,
            0,
            0,
            p::Extent::committed,
            std::exchange(updated.token, {}),
            std::exchange(updated.bytes, {})};
}
}
