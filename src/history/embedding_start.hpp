#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "embedding_resume.hpp"

namespace pal::native_v1::memory::embedding_resume {
namespace detail {
inline std::variant<std::string, Receipt> read_patch(std::string path) {
    constexpr std::uint64_t limit = 1024 * 1024;
    if (path.empty() || path.find('\0') != path.npos)
        return Receipt{Stage::input, {}, "Embedding patch path invalid"};
    p::Descriptor file(::pal::native_v1::posix::open_file(
        path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (!file.valid())
        return Receipt{Stage::input, {}, "Embedding patch unavailable", 0, errno};
    auto stamp = p::fingerprint(file.get(), 0);
    if (!stamp.failure.ok() || stamp.value.size > limit)
        return Receipt{
            Stage::input, {}, "Embedding patch invalid or too large", 0, stamp.failure.system};
    std::string text(stamp.value.size, '\0');
    if (!p::read_bytes(file.get(), std::as_writable_bytes(std::span(text))))
        return Receipt{Stage::input, {}, "Embedding patch read failed", 0, errno};
    auto after = p::fingerprint(file.get(), 0);
    if (!after.failure.ok() || after.value != stamp.value)
        return Receipt{Stage::input, {}, "Embedding patch changed during read", 0, ESTALE};
    if (auto error = file.close())
        return Receipt{Stage::input, {}, "Embedding patch close failed", 0, error};
    return text;
}
inline std::optional<Json> parse_patch(std::string raw, bool allow_empty) {
    if (!std::holds_alternative<ir::JsonObjectMembers>(ir::split_json_object_strict(raw)))
        return {};
    auto parsed = ir::parse_json(raw);
    auto* value = std::get_if<Json>(&parsed);
    if (!value || !value->is_object() || (value->empty() && !allow_empty))
        return {};
    if (!value->empty() && !cfg::decode(value->dump()))
        return {};
    return std::get<Json>(transfer::move(parsed));
}
template <Facet Provider> struct Declaration {
    lease::access::exclusive_access<Provider> facet;
    Receipt declare(std::string root, Json patch, std::string expected, bool remote_only) {
        auto source = current(root);
        if (!source)
            return {Stage::observation, {}, "Native current memory generation unavailable"};
        p::Descriptor directory(::pal::native_v1::posix::open_file(
            root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!directory.valid())
            return {Stage::observation, {}, "Native runtime directory unavailable", 0, errno};
        auto opened = cfg::read(directory.get());
        auto* current_config = std::get_if<cfg::Source>(&opened);
        if (!current_config)
            return {Stage::observation, {}, "Native runtime configuration unavailable"};
        auto before = cfg::digest(current_config->text);
        auto rendered = resolve(current_config->text, patch);
        if (auto* error = std::get_if<ResolveCode>(&rendered))
            return {Stage::input, {}, resolve_error(*error)};
        if (!before)
            return {Stage::observation, {}, "Native configuration digest unavailable"};
        auto target = std::get<config::EmbeddingRender>(transfer::move(rendered));
        auto after = cfg::digest(target.bytes);
        if (!after || !cfg::unchanged(directory.get(), &*current_config))
            return {Stage::observation, {}, "Native configuration changed during declaration"};
        if (auto error = current_config->file.close())
            return {Stage::observation, {}, "Native configuration close refused", 0, error};
        if (auto error = directory.close())
            return {Stage::observation, {}, "Native runtime directory close refused", 0, error};
        if (remote_only && target.configuration.embedding_ollama_remote_base_urls.empty())
            return {Stage::input,
                    {},
                    "Remote-only embedding requires a configured remote Ollama endpoint"};

        Request request{Action::describe};
        request.patch.assign(patch.dump());
        request.configuration.emplace(transfer::move(target).configuration);
        request.remote_only = remote_only;
        auto description = facet->invoke(transfer::move(request));
        if (!description.ok)
            return {Stage::provider,
                    {},
                    description.error.empty() ? "Native provider description refused"
                                              : std::exchange(description.error, {})};
        if (!std::holds_alternative<ir::JsonObjectMembers>(
                ir::split_json_object_strict(description.identity)))
            return {Stage::provider, {}, "Invalid provider identity receipt"};
        auto identity = ir::parse_json(description.identity);
        auto* value = std::get_if<Json>(&identity);
        if (!value || !profile(*value) || !description.digest.empty() || description.refreshed)
            return {Stage::provider, {}, "Invalid provider identity receipt"};

        auto nonce = p::random_hash();
        if (!nonce.failure.ok())
            return {Stage::input,
                    {},
                    "Native embedding run identity unavailable",
                    0,
                    nonce.failure.system};
        Json record{{"run_id", p::hex(nonce.value).substr(0, 32)},
                    {"stage", "creating"},
                    {"patch", transfer::move(patch)},
                    {"source_generation", *transfer::move(source)},
                    {"candidate_generation", nullptr},
                    {"target_identity", std::get<Json>(transfer::move(identity))},
                    {"config_before_digest", *transfer::move(before)},
                    {"config_target_digest", *transfer::move(after)},
                    {"refreshed", 0},
                    {"remote_only", remote_only}};
        auto saved = j::run(root, j::Operation::start, transfer::move(expected), record.dump());
        if (saved.stage != j::Stage::complete || saved.extent != p::Extent::committed) {
            auto error = journal_failure(Stage::journal, transfer::move(saved));
            error.effects.declaration = error.journal;
            return error;
        }
        Receipt result{Stage::complete,     transfer::move(saved).record, {}, 0, 0, 0, 0,
                       p::Extent::committed};
        result.effects.declaration = p::Extent::committed;
        return result;
    }
    static Receipt begin(Declaration input, std::string root, Json patch, std::string expected,
                         bool remote_only, unsigned batch) {
        auto declared =
            input.declare(root, transfer::move(patch), transfer::move(expected), remote_only);
        if (declared.stage != Stage::complete)
            return declared;
        auto result = run(transfer::move(root), batch, transfer::move(input).facet);
        result.effects.declaration = declared.effects.declaration;
        return result;
    }
};
struct LegacyFacts {
    bool space = false, unidentified = false;
};
inline std::variant<bool, int> table(sqlite3* db, std::string name) {
    auto opened = metadata::detail::statement(
        db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?1", transfer::move(name));
    if (auto* error = std::get_if<int>(&opened))
        return *error;
    auto statement = std::get<sqlite::Statement>(transfer::move(opened));
    auto code = sqlite3_step(statement.get());
    if (code == SQLITE_DONE)
        return false;
    if (code != SQLITE_ROW)
        return code;
    code = sqlite3_step(statement.get());
    return code == SQLITE_DONE ? std::variant<bool, int>(true)
                               : std::variant<bool, int>(SQLITE_CORRUPT);
}
inline std::variant<LegacyFacts, int> legacy_facts(std::string path) {
    p::Descriptor file(::pal::native_v1::posix::open_file(
        path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (!file.valid() || !p::fingerprint(file.get(), 0).failure.ok())
        return SQLITE_CANTOPEN;
    auto opened = data::detail::open(transfer::move(path), true);
    if (auto* error = std::get_if<int>(&opened))
        return *error;
    auto db = std::get<sqlite::Database>(transfer::move(opened));
    auto present = table(db.get(), "memory_embedding_space");
    if (auto* error = std::get_if<int>(&present))
        return *error;
    if (std::get<bool>(present)) {
        auto space = metadata::detail::statement(
            db.get(),
            "SELECT profile_json,dimension FROM memory_embedding_space WHERE singleton=1");
        if (auto* error = std::get_if<int>(&space))
            return *error;
        auto statement = std::get<sqlite::Statement>(transfer::move(space));
        auto code = sqlite3_step(statement.get());
        if (code == SQLITE_ROW) {
            auto profile = sqlite::column_text(statement.get(), 0);
            if (!profile.valid || !profile.value ||
                !std::holds_alternative<ir::JsonObjectMembers>(
                    ir::split_json_object_strict(*profile.value)))
                return SQLITE_CORRUPT;
            if (sqlite3_step(statement.get()) != SQLITE_DONE)
                return SQLITE_CORRUPT;
            return LegacyFacts{true, false};
        }
        if (code != SQLITE_DONE)
            return code;
    }
    for (auto name : {"memory_embeddings", "memory_embedding_vec"}) {
        auto exists = table(db.get(), name);
        if (auto* error = std::get_if<int>(&exists))
            return *error;
        if (!std::get<bool>(exists))
            continue;
        auto sql = std::string("SELECT 1 FROM ") + name + " LIMIT 1";
        auto opened = metadata::detail::statement(db.get(), sql.c_str());
        if (auto* error = std::get_if<int>(&opened))
            return *error;
        auto statement = std::get<sqlite::Statement>(transfer::move(opened));
        auto code = sqlite3_step(statement.get());
        if (code == SQLITE_ROW)
            return LegacyFacts{false, true};
        if (code != SQLITE_DONE)
            return code;
    }
    return LegacyFacts{};
}
}
template <Facet Provider>
inline Receipt migrate(std::string root, std::string patch_file, unsigned batch,
                       lease::access::exclusive_access<Provider> facet) {
    if (!facet || !batch || batch > 10000 || root.empty() || root.find('\0') != root.npos)
        return {Stage::input, {}, "Invalid embedding migration input"};
    auto loaded = detail::read_patch(transfer::move(patch_file));
    if (std::holds_alternative<Receipt>(loaded))
        return std::get<Receipt>(transfer::move(loaded));
    auto patch = detail::parse_patch(std::get<std::string>(transfer::move(loaded)), false);
    if (!patch)
        return {Stage::input, {}, "Supply at least one valid non-null embedding setting"};
    auto current = j::run(root, j::Operation::recover, {}, {});
    if (current.stage != j::Stage::complete)
        return detail::journal_failure(Stage::recover_journal, transfer::move(current));
    if (!current.record.empty()) {
        auto record = j::decode(current.record);
        if (!record || record->state != j::State::Completed)
            return {
                Stage::input,
                {},
                "Embedding migration is incomplete; keep Pal stopped and run pal memory embedding resume"};
    }
    return detail::Declaration<Provider>::begin({transfer::move(facet)}, transfer::move(root),
                                                transfer::move(patch).value(),
                                                transfer::move(current).token, false, batch);
}
template <Facet Provider>
inline Receipt upgrade(std::string root, std::string legacy_path, bool remote_only,
                       lease::access::exclusive_access<Provider> facet) {
    if (!facet || root.empty() || root.find('\0') != root.npos || legacy_path.empty() ||
        legacy_path.find('\0') != legacy_path.npos)
        return {Stage::input, {}, "Invalid legacy embedding migration input"};
    auto current = j::run(root, j::Operation::recover, {}, {});
    if (current.stage != j::Stage::complete)
        return detail::journal_failure(Stage::recover_journal, transfer::move(current));
    auto record = current.record.empty() ? std::optional<j::Record>{} : j::decode(current.record);
    if (record && record->state != j::State::Completed) {
        if (!record->value["patch"].empty())
            return {
                Stage::input,
                {},
                "Embedding migration is incomplete; keep Pal stopped and run pal memory embedding resume"};
        if (remote_only && !record->value.value("remote_only", false)) {
            wire_json::put(&record->value, "remote_only", true);
            auto noted = j::run(root, j::Operation::note, std::exchange(current.token, {}),
                                record->value.dump());
            if (noted.stage != j::Stage::complete)
                return detail::journal_failure(Stage::journal, transfer::move(noted));
        }
        return run(transfer::move(root), 4, transfer::move(facet));
    }
    auto generation = detail::current(root);
    if (!generation)
        return {Stage::observation, {}, "Native current memory generation unavailable"};
    auto observed =
        detail::legacy_facts(root + "/memory/generations/" + *generation + "/memory.sqlite3");
    if (auto* error = std::get_if<int>(&observed))
        return {Stage::observation,
                {},
                "Native embedding provenance observation refused",
                0,
                0,
                *error};
    auto facts = std::get<detail::LegacyFacts>(observed);
    if (!facts.unidentified && *generation == "migrated" && !facts.space) {
        auto legacy = detail::legacy_facts(transfer::move(legacy_path));
        if (auto* error = std::get_if<int>(&legacy))
            return {Stage::observation,
                    {},
                    "Native legacy embedding provenance observation refused",
                    0,
                    0,
                    *error};
        facts.unidentified = std::get<detail::LegacyFacts>(legacy).unidentified;
    }
    if (!facts.unidentified)
        return {Stage::not_needed};
    return detail::Declaration<Provider>::begin({transfer::move(facet)}, transfer::move(root),
                                                Json::object(), transfer::move(current).token,
                                                remote_only, 4);
}
}
