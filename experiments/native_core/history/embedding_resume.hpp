#pragma once
#include "embedding_journal.hpp"
#include "embedding_facet.hpp"
#include "generation_reindex.hpp"
#include "generation_data.hpp"
#include "l3_inventory_record.hpp"
#include "embedding_url_policy.hpp"
#include <ctime>
#include <cmath>

namespace pal::native_v1::memory::embedding_resume {
namespace j = embedding_journal;
namespace cfg = embedding_configuration;
namespace p = persistence;
namespace l3 = l3_inventory;
using Json = ir::Json;

enum class Stage {
    complete,
    input,
    recover_journal,
    recover_fence,
    observation,
    candidate,
    provider,
    journal,
    verification,
    publication,
    configuration,
    cleanup,
    not_needed
};
struct EffectEvidence {
    p::Extent recovered_guard = p::Extent::not_applied, recovered_marker = p::Extent::not_applied;
    p::Extent snapshot = p::Extent::not_applied, reservation = p::Extent::not_applied;
    p::Extent seal = p::Extent::not_applied, publication = p::Extent::not_applied,
              configuration = p::Extent::not_applied;
    p::Extent declaration = p::Extent::not_applied;
};
struct Receipt {
    Stage stage = Stage::complete;
    std::string record{}, error{};
    int native_code = 0, system = 0, sqlite = 0, cleanup = 0;
    p::Extent journal = p::Extent::not_applied;
    EffectEvidence effects{};
};
namespace detail {
inline std::optional<std::string> timestamp() {
    auto now = std::time(nullptr);
    std::tm time{};
    char buffer[40]{};
    if (now == std::time_t(-1) || !gmtime_r(&now, &time) ||
        !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S+00:00", &time))
        return {};
    return std::string(buffer);
}
inline std::optional<std::string> current(std::string root) {
    auto opened = l3::detail::open_read(root + "/memory/archive.sqlite3", l3::Stage::catalogue);
    auto* db = std::get_if<sqlite::Database>(&opened);
    if (!db)
        return {};
    auto selected = l3::detail::committed(db->get());
    auto* value = std::get_if<std::string>(&selected);
    return value ? std::optional<std::string>(std::move(*value)) : std::nullopt;
}
// One actual rendered target configuration, including the provider's
// unchanged transport tuning. The plugin never reparses config.toml.
enum class ResolveCode { invalid_patch, invalid_url, url_validator_unavailable, configuration };
using Resolve = std::variant<config::EmbeddingRender, ResolveCode>;
inline std::string resolve_error(ResolveCode code) {
    switch (code) {
    case ResolveCode::invalid_patch:
        return "Invalid typed embedding settings";
    case ResolveCode::invalid_url:
        return "Embedding URLs must be valid HTTP(S) without embedded credentials";
    case ResolveCode::url_validator_unavailable:
        return "Native embedding URL validator unavailable";
    case ResolveCode::configuration:
        return "Native target embedding configuration cannot be rendered";
    }
    return "Native embedding configuration refused";
}
inline Resolve resolve(std::string source, Json patch) {
    if (!patch.is_object())
        return ResolveCode::invalid_patch;
    if (patch.empty()) {
        auto loaded = config::parse_runtime_config(source);
        if (loaded.code != config::LoadCode::loaded)
            return ResolveCode::configuration;
        return config::EmbeddingRender{std::move(source), std::move(loaded.value)};
    }
    auto edits = cfg::decode(patch.dump());
    if (!edits)
        return ResolveCode::invalid_patch;
    auto urls = embedding_url_policy::validate(*edits);
    if (urls == embedding_url_policy::Code::invalid)
        return ResolveCode::invalid_url;
    if (urls == embedding_url_policy::Code::unavailable)
        return ResolveCode::url_validator_unavailable;
    auto rendered = config::render_embedding_config(std::move(source), std::move(*edits));
    auto* target = std::get_if<config::EmbeddingRender>(&rendered);
    return target ? Resolve(std::move(*target)) : Resolve(ResolveCode::configuration);
}
inline std::optional<metadata::Profile> profile(Json value) {
    if (!value.is_object())
        return {};
    metadata::Profile result;
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (it->is_null())
            result.emplace(it.key(), std::nullopt);
        else if (it->is_string())
            result.emplace(it.key(), it->get<std::string>());
        else
            return {};
    }
    return result;
}
inline std::variant<l3::Inventory, int> inventory(std::string root, std::string generation) {
    auto opened =
        data::detail::open(root + "/memory/generations/" + generation + "/memory.sqlite3", true);
    if (auto* error = std::get_if<int>(&opened))
        return *error;
    auto db = std::get<sqlite::Database>(std::move(opened));
    auto counts = l3::detail::inventory(db.get());
    if (auto* error = std::get_if<l3::Fault>(&counts))
        return error->sqlite ? error->sqlite : SQLITE_CORRUPT;
    return std::get<l3::Inventory>(std::move(counts));
}
inline int matching_space(std::string root, std::string generation, metadata::Profile expected) {
    auto opened =
        data::detail::open(root + "/memory/generations/" + generation + "/memory.sqlite3", true);
    if (auto* error = std::get_if<int>(&opened))
        return *error;
    auto db = std::get<sqlite::Database>(std::move(opened));
    return reindex::detail::profile_matches(db.get(), std::move(expected));
}
inline std::variant<embedding_coverage::Sample, int>
vectors(std::string root, std::string generation, metadata::Profile expected) {
    auto opened =
        data::detail::open(root + "/memory/generations/" + generation + "/memory.sqlite3", true);
    if (auto* error = std::get_if<int>(&opened))
        return *error;
    auto db = std::get<sqlite::Database>(std::move(opened));
    return embedding_coverage::verify(db.get(), std::move(expected));
}
inline Receipt journal_failure(Stage stage, j::Receipt value) {
    return {
        stage,
        {},
        "Native embedding journal refused (stage=" + std::to_string(static_cast<int>(value.stage)) +
            ", extent=" + std::to_string(static_cast<int>(value.extent)) + ")",
        static_cast<int>(value.stage),
        value.system,
        0,
        value.cleanup,
        value.extent};
}
}
inline Receipt run(std::string root, unsigned batch, std::unique_ptr<Facet> facet) {
    using namespace detail;
    if (root.empty() || root.find('\0') != root.npos || !batch || batch > 10000 || !facet)
        return {Stage::input, {}, "Invalid embedding migration input"};
    auto recovered = j::run(root, j::Operation::recover, {}, {});
    if (recovered.stage != j::Stage::complete)
        return journal_failure(Stage::recover_journal, std::move(recovered));
    auto decoded = j::decode(recovered.record);
    if (!decoded)
        return {Stage::input, {}, "No embedding migration to resume"};
    auto record = std::move(decoded->value);
    auto token = std::move(recovered.token);
    auto durable = std::move(recovered.record);
    auto source = decoded->source;
    auto candidate = decoded->candidate;
    auto state = decoded->state;
    bool opened = false;
    EffectEvidence effects;
    auto close = [&] {
        if (!opened)
            return Reply{true};
        opened = false;
        return facet->invoke({Action::close});
    };
    auto write = [&](j::Operation op) -> std::optional<Receipt> {
        auto reply = j::run(root, op, token, record.dump());
        if (reply.stage != j::Stage::complete || reply.extent != p::Extent::committed) {
            auto result = journal_failure(Stage::journal, std::move(reply));
            result.effects = effects;
            auto closed = close();
            if (!closed.ok)
                result.error += "; provider close failed: " + closed.error;
            return result;
        }
        auto updated = j::decode(reply.record);
        if (!updated) {
            auto closed = close();
            return Receipt{Stage::journal,
                           {},
                           closed.ok ? "Invalid committed journal receipt"
                                     : "Invalid committed journal receipt; provider close failed",
                           0,
                           0,
                           0,
                           0,
                           p::Extent::committed,
                           effects};
        }
        token = std::move(reply.token);
        durable = std::move(reply.record);
        record = std::move(updated->value);
        state = updated->state;
        candidate = std::move(updated->candidate);
        return {};
    };
    auto refuse = [&](Stage stage, std::string error, int native_code = 0, int system = 0,
                      int sqlite = 0, int cleanup = 0) {
        auto closed = close();
        if (!closed.ok)
            error += "; provider close failed: " + closed.error;
        // Restore the last acknowledged durable record before recording a
        // failure; an uncommitted proposed payload is not a journal fact.
        auto previous = j::decode(durable);
        if (!previous)
            return Receipt{Stage::journal, {},     "Invalid durable journal receipt",
                           native_code,    system, sqlite,
                           cleanup};
        record = std::move(previous->value);
        if (error.empty() || !ir::valid_utf8(error))
            error = "Native embedding migration refused without valid diagnostic text";
        record["error"] = error;
        if (auto fault = write(j::Operation::note)) {
            fault->error = error + "; " + fault->error;
            return std::move(*fault);
        }
        return Receipt{stage,  durable, std::move(error),     native_code, system,
                       sqlite, cleanup, p::Extent::committed, effects};
    };
    if (state == j::State::Completed)
        return {Stage::complete, std::move(durable)};
    auto fence = fence::recover(root);
    effects.recovered_guard = static_cast<p::Extent>(fence.guard);
    effects.recovered_marker = static_cast<p::Extent>(fence.catalogue);
    if (fence.stage != fence::Stage::complete)
        return refuse(Stage::recover_fence, "Native memory fence recovery refused",
                      static_cast<int>(fence.stage), fence.system, fence.sqlite, fence.cleanup);
    auto head = current(root);
    if (!head || (*head != source && (!candidate || *head != *candidate)))
        return refuse(Stage::observation,
                      "Current memory generation changed; migration cannot overwrite it");
    auto before = record["config_before_digest"].get<std::string>(),
         target = record["config_target_digest"].get<std::string>();
    auto directory =
        p::Descriptor(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!directory.valid())
        return refuse(Stage::observation, "Native runtime configuration unavailable", 0, errno);
    auto config = cfg::read(directory.get());
    auto* configuration = std::get_if<cfg::Source>(&config);
    auto digest = configuration ? cfg::digest(configuration->text) : std::nullopt;
    if (!digest || (*digest != before && *digest != target))
        return refuse(Stage::observation,
                      "Runtime configuration changed since planning; reconcile before resuming");
    std::optional<config::RuntimeConfig> provider_config;
    if (!candidate || *head != *candidate) {
        auto rendered = resolve(configuration->text, record["patch"]);
        if (auto* error = std::get_if<ResolveCode>(&rendered))
            return refuse(Stage::observation, resolve_error(*error));
        auto target_config = std::get<config::EmbeddingRender>(std::move(rendered));
        auto planned_digest = cfg::digest(target_config.bytes);
        if (!planned_digest || *planned_digest != target)
            return refuse(
                Stage::observation,
                "Rendered embedding configuration differs from the durable target digest");
        provider_config = std::move(target_config.configuration);
    }
    if (auto error = configuration->file.close())
        return refuse(Stage::observation, "Native configuration close refused", 0, error);
    if (auto error = directory.close())
        return refuse(Stage::observation, "Native runtime directory close refused", 0, error);

    if (!candidate) {
        auto stamp = timestamp();
        auto nonce = p::random_hash();
        if (!stamp || !nonce.failure.ok())
            return refuse(Stage::candidate, "Native candidate identity unavailable");
        auto identity = "gen_" + p::hex(nonce.value).substr(0, 32);
        auto made = data::run(root, static_cast<unsigned>(data::Operation::reserve_snapshot),
                              source, identity, 0, std::move(*stamp));
        effects.snapshot = static_cast<p::Extent>(made.candidate);
        effects.reservation = static_cast<p::Extent>(made.catalogue);
        if (made.stage != data::Stage::complete || made.system || made.sqlite || made.crypto ||
            made.cleanup || !made.created || made.candidate != data::Extent::committed ||
            made.catalogue != data::Extent::committed || !made.table.empty() ||
            !made.digest.empty() || !made.documents.empty())
            return refuse(Stage::candidate, "Native candidate creation refused",
                          static_cast<int>(made.stage), made.system, made.sqlite, made.cleanup);
        record["candidate_generation"] = identity;
        record["stage"] = "preparing_indexes";
        if (auto error = write(j::Operation::candidate))
            return std::move(*error);
    }
    if (!candidate)
        return refuse(Stage::journal, "Native candidate receipt unavailable");
    if (*head != *candidate) {
        auto expected = profile(record["target_identity"]);
        if (!expected)
            return refuse(Stage::provider, "Invalid target embedding identity");
        auto expected_digest = record.value("model_digest", std::string{});
        Request request{Action::open, *candidate, record["patch"].dump(), expected_digest};
        request.remote_only = record.value("remote_only", false);
        request.configuration = std::move(provider_config);
        opened = true;
        auto bound = facet->invoke(std::move(request));
        if (!bound.ok)
            return refuse(Stage::provider, std::move(bound.error));
        auto parsed = ir::parse_json(bound.identity);
        auto* identity = std::get_if<Json>(&parsed);
        if (!identity || profile(std::move(*identity)) != expected)
            return refuse(Stage::provider,
                          "Target embedding identity changed since migration was planned");
        if (!expected_digest.empty() && bound.digest != expected_digest)
            return refuse(Stage::provider, "Pinned embedding digest changed");
        if (expected_digest.empty() && !bound.digest.empty()) {
            record["model_digest"] = std::move(bound.digest);
            record["stage"] = "preparing_indexes";
            record["refreshed"] = 0;
            record.erase("inventory");
            if (auto error = write(j::Operation::pin))
                return std::move(*error);
        }
        auto matching = matching_space(root, *candidate, *expected);
        if (matching != SQLITE_OK && matching != SQLITE_NOTFOUND && matching != SQLITE_CONSTRAINT)
            return refuse(Stage::verification, "Native embedding space observation refused", 0, 0,
                          matching);
        auto rebuild = state == j::State::Preparing || matching != SQLITE_OK;
        Request prepare{Action::prepare};
        prepare.rebuild = rebuild;
        auto prepared = facet->invoke(std::move(prepare));
        if (!prepared.ok)
            return refuse(Stage::provider, std::move(prepared.error));
        if (rebuild) {
            record["stage"] = "reindexing";
            if (auto error = write(j::Operation::rebuild))
                return std::move(*error);
        }
        for (;;) {
            auto counts = inventory(root, *candidate);
            if (auto* error = std::get_if<int>(&counts))
                return refuse(Stage::verification, "Native embedding inventory refused", 0, 0,
                              *error);
            auto pending = std::get<l3::Inventory>(counts).retryable();
            if (pending == 0)
                break;
            Request step{Action::refresh};
            step.batch = batch;
            auto refreshed = facet->invoke(std::move(step));
            if (!refreshed.ok)
                return refuse(Stage::provider, std::move(refreshed.error));
            auto after = inventory(root, *candidate);
            if (auto* error = std::get_if<int>(&after))
                return refuse(Stage::verification, "Native embedding inventory refused", 0, 0,
                              *error);
            auto prior = j::count(record["refreshed"]);
            if (!prior || refreshed.refreshed > UINT64_MAX - *prior)
                return refuse(Stage::provider, "Embedding refresh count overflow");
            record["refreshed"] = *prior + refreshed.refreshed;
            auto observed = std::get<l3::Inventory>(std::move(after));
            auto remaining = observed.retryable();
            record["inventory"] = l3::inventory_record(std::move(observed));
            if (auto error = write(j::Operation::progress))
                return std::move(*error);
            if (!refreshed.error.empty() || !refreshed.refreshed || remaining >= pending)
                return refuse(Stage::provider, refreshed.error.empty()
                                                   ? "Embedding rebuild made no progress"
                                                   : std::move(refreshed.error));
        }
        auto coverage = vectors(root, *candidate, *expected);
        if (auto* error = std::get_if<int>(&coverage))
            return refuse(Stage::verification, "Embedding coverage or vector validation failed", 0,
                          0, *error);
        auto sample = std::get<embedding_coverage::Sample>(std::move(coverage));
        if (!sample.document.empty() && !sample.text.empty()) {
            Request query{Action::retrieval};
            query.document = std::move(sample.document);
            query.text = std::move(sample.text);
            query.batch = sample.limit;
            auto verified = facet->invoke(std::move(query));
            if (!verified.ok)
                return refuse(Stage::provider, std::move(verified.error));
        }
        auto closed = close();
        if (!closed.ok)
            return refuse(Stage::cleanup, std::move(closed.error));
        record["stage"] = "publishing";
        record["verification"] = std::string(j::verified);
        if (auto error = write(j::Operation::verify))
            return std::move(*error);
        auto stamp = timestamp();
        if (!stamp)
            return refuse(Stage::publication, "Native publication timestamp unavailable");
        auto published =
            reindex::publish(root, source, *candidate, record["target_identity"].dump(),
                             std::move(*stamp), reindex::Verification::embedding_complete);
        effects.seal = static_cast<p::Extent>(published.candidate);
        effects.publication = static_cast<p::Extent>(published.catalogue);
        auto complete_fence = [&](std::optional<active_fence::Receipt> const& value, bool held) {
            return value && value->stage == active_fence::Stage::complete && !value->system &&
                   !value->sqlite && !value->cleanup && !value->compensation_error &&
                   value->generation == source && value->held == held &&
                   value->catalogue == fence::Extent::committed &&
                   value->restored == fence::Extent::not_applied &&
                   value->guard == (held ? fence::Extent::committed : fence::Extent::not_applied);
        };
        if (published.stage != reindex::Stage::complete || published.system || published.sqlite ||
            published.cleanup || published.candidate != reindex::Extent::committed ||
            published.catalogue != reindex::Extent::committed ||
            published.generation != *candidate || !published.table.empty() ||
            !complete_fence(published.acquired, true) || !complete_fence(published.released, false))
            return refuse(
                Stage::publication,
                "Native embedding publication refused (extent=" +
                    std::to_string(static_cast<int>(published.catalogue)) + ")" +
                    (published.table.empty() ? std::string{} : "; table=" + published.table),
                static_cast<int>(published.stage), published.system, published.sqlite,
                published.cleanup);
    }
    record["stage"] = "configuring";
    if (auto error = write(j::Operation::published))
        return std::move(*error);
    if (!record["patch"].empty()) {
        auto committed = cfg::run(root, record["patch"].dump(), before, target);
        effects.configuration = committed.extent;
        if (committed.stage != cfg::Stage::complete || committed.extent != p::Extent::committed ||
            committed.digest != target)
            return refuse(Stage::configuration,
                          "Native embedding configuration refused (extent=" +
                              std::to_string(static_cast<int>(committed.extent)) + ")",
                          static_cast<int>(committed.stage), committed.system, 0,
                          committed.cleanup);
    }
    record["stage"] = "completed";
    record["config_after_digest"] = target;
    record["error"] = "";
    if (auto error = write(j::Operation::finish))
        return std::move(*error);
    return {Stage::complete, std::move(durable), {}, 0, 0, 0, 0, p::Extent::committed, effects};
}
}
