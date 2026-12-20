#include "sqlite_offline.hpp"
#include "sqlite_reviewed_merge.hpp"
#include "sqlite_candidate_check.hpp"
#include "sqlite_generation.hpp"
#include "sqlite_batch.hpp"
#include "sqlite_space.hpp"
#include "sqlite_mutation.hpp"
#include "../history/generation_retention.hpp"
#include "sqlite_refresh.hpp"
#include "../bootstrap/review_image.hpp"
#include "sqlite_vectors.hpp"
#include "sqlite_search_text.hpp"
namespace {
using namespace pal::native_v1;
using namespace bootstrap;
namespace l3 = memory::l3_inventory;
namespace db = l3::detail;
using persistence::Descriptor;
// Match the resident swap-status read budget. A concurrent status poll
// can hold a transient catalogue lock even with an unchanged head.
constexpr int observation_ms = 250;
constexpr auto directory_flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
template <class Read>
ReviewBindingProof inspect(ReviewProviderSelection input, Read read, bool write = false) noexcept {
    ReviewBindingProof refused{ReviewBindingCode::refused,
                               input.provider,
                               input.generation,
                               {},
                               false,
                               "Physical Memory repository binding unavailable"};
    ReviewBindingProof unknown{ReviewBindingCode::unconfirmed,
                               input.provider,
                               input.generation,
                               {},
                               false,
                               "Physical Memory binding observation unconfirmed"};
    if (input.provider != "sqlite_vec_l3" || input.root.empty() ||
        input.root.find('\0') != std::string::npos ||
        (!input.generation.empty() && !db::generation_name(input.generation)))
        return refused;
    auto observe = [&] {
        return l3::providers(input.root, Descriptor(::open(input.root.c_str(), directory_flags)),
                             observation_ms);
    };
    auto first = observe();
    auto* selected = std::get_if<l3::ProviderSnapshot>(&first);
    if (!selected)
        return unknown;
    if (input.generation.empty()) {
        if (selected->provider == input.provider)
            return refused;
        return {ReviewBindingCode::complete, input.provider, {}, {}, false, {}};
    }
    if (selected->provider != input.provider || selected->generation != input.generation)
        return refused;
    Descriptor root(::open(input.root.c_str(), directory_flags));
    Descriptor memory(::openat(root.get(), "memory", directory_flags));
    Descriptor generations(::openat(memory.get(), "generations", directory_flags));
    Descriptor directory(::openat(generations.get(), input.generation.c_str(), directory_flags));
    if (!directory.valid())
        return unknown;
    auto readers = db::regular(directory.get(), "readers.lock");
    if (!readers.valid() || ::flock(readers.get(), LOCK_SH | LOCK_NB))
        return unknown;
    auto source = db::regular(directory.get(), "memory.sqlite3");
    if (!source.valid())
        return unknown;
    Descriptor writer;
    auto path = input.root + "/memory/generations/" + input.generation + "/memory.sqlite3";
    sqlite::Database connection;
    if (write) {
        writer = Descriptor(
            ::openat(directory.get(), "writer.lock",
                     O_WRONLY | O_APPEND | O_CREAT | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW, 0600));
        struct stat lock{};
        if (!writer.valid() || ::fstat(writer.get(), &lock) || !S_ISREG(lock.st_mode) ||
            ::flock(writer.get(), LOCK_EX | LOCK_NB) ||
            !db::same_entry(directory.get(), "writer.lock", writer.get()))
            return unknown;
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(
            path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW,
            nullptr);
        connection.reset(raw);
        if (code != SQLITE_OK || sqlite3_busy_timeout(raw, observation_ms) != SQLITE_OK ||
            !db::same_entry(directory.get(), "memory.sqlite3", source.get()) ||
            !memory::indexing::execute(raw, "BEGIN IMMEDIATE"))
            return unknown;
    } else {
        auto opened = db::open_read(path, l3::Stage::generation, observation_ms);
        auto* value = std::get_if<sqlite::Database>(&opened);
        if (!value)
            return unknown;
        connection = std::move(*value);
    }
    constexpr auto schema =
        "SELECT 1 FROM memory_facts LIMIT 0; SELECT 1 FROM memory_cases LIMIT 0; SELECT 1 FROM memory_batch_receipts LIMIT 0;";
    if (sqlite3_exec(connection.get(), schema, nullptr, nullptr, nullptr) != SQLITE_OK)
        return unknown;
    auto valid = read(connection.get());
    if (!valid)
        return unknown;
    auto second = observe();
    auto* current = std::get_if<l3::ProviderSnapshot>(&second);
    if (!current || !db::same_entry(root.get(), "memory", memory.get()) ||
        !db::same_entry(memory.get(), "generations", generations.get()) ||
        !db::same_entry(generations.get(), input.generation.c_str(), directory.get()) ||
        !db::same_entry(directory.get(), "readers.lock", readers.get()) ||
        !db::same_entry(directory.get(), "memory.sqlite3", source.get()))
        return unknown;
    if (current->provider != input.provider || current->generation != input.generation)
        return refused;
    if (write && !db::same_entry(directory.get(), "writer.lock", writer.get()))
        return unknown;
    if (db::close_read(std::move(connection)) || (write && writer.close()))
        return unknown;
    for (auto* file : {&source, &readers, &directory, &generations, &memory, &root})
        if (file->close())
            return unknown;
    return {
        ReviewBindingCode::complete, input.provider, input.generation, input.generation, true, {}};
}
ReviewBindingProof binding(ReviewProviderSelection input) noexcept {
    return inspect(std::move(input), [](sqlite3*) noexcept { return true; });
}
memory::recall::FacetReply exact(ReviewProviderSelection input,
                                 memory::recall::Query query) noexcept {
    memory::recall::FacetReply refused{
        false, input.provider, {}, {}, "Memory recall binding unavailable"};
    if (query.provider != input.provider || input.generation.empty() || query.mem_ref.empty())
        return refused;
    std::optional<memory::recall::FacetReply> reply;
    auto proof = inspect(input, [&](sqlite3* data) noexcept {
        auto opened = db::open_read(input.root + "/memory/archive.sqlite3", l3::Stage::catalogue,
                                    observation_ms);
        auto* catalog = std::get_if<sqlite::Database>(&opened);
        if (!catalog)
            return false;
        auto head = db::committed_binding(catalog->get());
        auto* active = std::get_if<l3::ProviderSnapshot>(&head);
        if (active && active->generation == input.generation && active->provider == input.provider)
            reply =
                memory::documents::exact(data, catalog->get(), input.generation, std::move(query));
        return !db::close_read(std::move(*catalog)) && reply.has_value();
    });
    if (proof.code != ReviewBindingCode::complete || !proof.ready || !reply)
        return refused;
    return std::move(*reply);
}
std::string join_terms(std::vector<std::string> values, char delimiter) noexcept {
    std::string result;
    for (auto& value : values) {
        auto stripped = text::strip(std::move(value));
        if (stripped.empty())
            continue;
        if (!result.empty())
            result += delimiter;
        result += stripped;
    }
    return result;
}
std::optional<memory::vectors::Space> space_for(ReviewProviderSelection input,
                                                memory::vectors::Identity identity) noexcept {
    std::optional<memory::vectors::Space> before;
    auto admitted = inspect(input, [&](sqlite3* data) noexcept {
        auto opened = db::open_read(input.root + "/memory/archive.sqlite3", l3::Stage::catalogue,
                                    observation_ms);
        auto* catalog = std::get_if<sqlite::Database>(&opened);
        if (!catalog)
            return false;
        before = memory::vectors::check(data, catalog->get(), input.generation, identity);
        return !db::close_read(std::move(*catalog)) && before.has_value();
    });
    if (admitted.code != ReviewBindingCode::complete || !admitted.ready || !before)
        return {};
    return before;
}
std::optional<std::string> embedding_input(ReviewProviderSelection input,
                                           memory::recall::Query query) noexcept {
    if (query.provider != input.provider || input.generation.empty() || !query.mem_ref.empty() ||
        query.limit < 1 || query.limit > 10)
        return {};
    auto identity = memory::embedding_identity::from_configuration(
        memory::vectors::configuration(input.embedding));
    if (!identity)
        return {};
    auto before = space_for(input, std::move(*identity));
    if (!before)
        return {};
    if (!before->available)
        return std::string{};
    return join_terms({join_terms(query.queries, '\n'), join_terms(query.topic_scope, ' ')}, '\n');
}
memory::recall::FacetReply search(ReviewProviderSelection input, memory::recall::Query query,
                                  ArchiveTokenizer tokenize, VectorProbe probe) noexcept {
    using Json = ir::Json;
    namespace rank = memory::ranking;
    memory::recall::FacetReply refused{
        false, input.provider, {}, {}, "Memory search could not be confirmed"};
    if (query.provider != input.provider || input.generation.empty() || !query.mem_ref.empty() ||
        query.limit < 1 || query.limit > 10 || !probe)
        return refused;
    auto text = join_terms(query.queries, '\n');
    auto vector_input = join_terms({text, join_terms(query.topic_scope, ' ')}, '\n');
    auto limit = std::max(query.limit * 4, 16);
    if (!utf8::valid_utf8(vector_input))
        return refused;
    auto normalized = memory::search_text::normalize(text, false);
    auto lowered = memory::search_text::lower(normalized);
    if (!lowered)
        return refused;
    auto tokens = memory::search_terms::terms(Json::array({normalized}), std::move(tokenize));
    if (!tokens)
        return refused;
    Json topics = Json::array();
    for (auto& item : query.topic_scope) {
        auto topic = memory::search_text::lower(memory::search_text::normalize(item, true));
        if (!topic)
            return refused;
        if (!topic->empty())
            topics.push_back(std::move(*topic));
    }
    // Do not hold a SQLite snapshot during the optional external request.
    auto identity = memory::embedding_identity::from_configuration(
        memory::vectors::configuration(input.embedding));
    if (!identity)
        return refused;
    auto before = space_for(input, *identity);
    if (!before)
        return refused;
    VectorSnapshot evidence;
    if (!before->available)
        evidence = {
            true,
            false,
            "[]",
            R"({"healthy":false,"detail":"generation index is rebuilding or its embedding identity differs"})",
            {}};
    else if (vector_input.empty())
        evidence = {true, true, "[]", R"({"healthy":true})", {}};
    else
        evidence = probe(vector_input);
    if (evidence.available != before->available)
        return refused;
    if (!evidence.accepted || !ir::valid_utf8(evidence.diagnostic))
        return refused;
    auto vector = Json::parse(evidence.embedding, nullptr, false);
    auto health = Json::parse(evidence.health, nullptr, false);
    if (!vector.is_array() || !health.is_object() || !health.contains("healthy") ||
        !health["healthy"].is_boolean() || (!evidence.available && !vector.empty()) ||
        ir::validate_wire_json(health))
        return refused;
    std::optional<memory::recall::FacetReply> reply;
    auto proof = inspect(input, [&](sqlite3* data) noexcept {
        auto opened = db::open_read(input.root + "/memory/archive.sqlite3", l3::Stage::catalogue,
                                    observation_ms);
        auto* catalog = std::get_if<sqlite::Database>(&opened);
        if (!catalog)
            return false;
        auto head = db::committed_binding(catalog->get());
        auto* active = std::get_if<l3::ProviderSnapshot>(&head);
        if (!active || active->generation != input.generation || active->provider != input.provider)
            return false;
        rank::Scores vectors;
        if (evidence.available) {
            auto space = memory::vectors::check(data, catalog->get(), input.generation, *identity);
            if (!space || !space->available)
                return false;
            if (!vector.empty()) {
                if (space->dimension && space->dimension != vector.size()) {
                    evidence.diagnostic =
                        "RuntimeError: Query vector differs from this generation's embedding space";
                } else {
                    auto matches =
                        memory::vectors::nearest(data, *identity, std::move(vector), limit);
                    if (!matches)
                        return false;
                    vectors = std::move(*matches);
                }
            }
        }
        auto sources = rank::candidates(data, std::move(*lowered), std::move((*tokens)[0]),
                                        std::move(topics), limit, std::move(vectors));
        if (!sources)
            return false;
        auto result = rank::score(data, catalog->get(), input.generation, query, *sources);
        if (db::close_read(std::move(*catalog)) || !result || ir::validate_wire_json(*result))
            return false;
        std::string mode;
        auto add = [&](std::string_view name) {
            if (!mode.empty())
                mode += '+';
            mode += name;
        };
        if (!sources->vectors.empty())
            add("vector");
        if (!sources->topics.empty())
            add("topic");
        if (!sources->lexical.empty())
            add("lexical");
        bool degraded = !vector_input.empty() && !evidence.diagnostic.empty();
        Json metadata = {
            {"index_refresh",
             {{"refreshed", 0}, {"vector_available", evidence.available}, {"read_only", true}}},
            {"embedding_health", health},
            {"refreshed_embeddings", 0},
            {"generation_id", input.generation},
            {"vector_available", evidence.available},
            {"candidate_count", (*result)["candidate_count"]},
            {"candidate_sources",
             {{"vector", sources->vectors.size()},
              {"topic", sources->topics.size()},
              {"fts_jieba", sources->fts},
              {"like", sources->like}}},
            {"retrieval_mode", mode.empty() ? "none" : mode},
            {"fusion_strategy", "ranked-hybrid-v1"},
            {"degraded", degraded},
            {"degraded_reason", degraded ? evidence.diagnostic : ""},
            {"embedding_healthy", health["healthy"]}};
        reply = memory::recall::FacetReply{
            true, input.provider, (*result)["hits"].dump(), metadata.dump(), {}};
        return true;
    });
    if (proof.code != ReviewBindingCode::complete || !proof.ready || !reply)
        return refused;
    return std::move(*reply);
}
// Claim only a proven empty space. A crash between the two stores can
// resume the catalogue claim without replacing existing vector provenance.
bool ensure_space(ReviewProviderSelection input, memory::vectors::Identity const& id) noexcept {
    auto before = space_for(input, id);
    if (!before)
        return false;
    if (before->available)
        return true;
    bool claim = false;
    auto proof = inspect(
        input,
        [&](sqlite3* data) {
            auto opened = db::open_read(input.root + "/memory/archive.sqlite3",
                                        l3::Stage::catalogue, observation_ms);
            auto* catalog = std::get_if<sqlite::Database>(&opened);
            if (!catalog || !memory::indexing::verify(data, catalog->get(), input, id))
                return false;
            return memory::changes::seed_space(data, catalog->get(), input, id, claim) &&
                   !db::close_read(std::move(*catalog));
        },
        true);
    if (!proof.ready)
        return false;
    if (claim) {
        auto result = memory::metadata::claim(input.root, input.generation, input.provider,
                                              memory::indexing::profile(id).dump());
        if (result.stage != memory::metadata::Stage::complete || result.cleanup || !result.present)
            return false;
    }
    auto after = space_for(input, id);
    return after && after->available;
}
namespace ix = memory::index_refresh;
RefreshPlan prepare(ReviewProviderSelection input, ix::Request request) noexcept {
    ix::Receipt refused{ix::Code::refused,
                        input.provider,
                        {},
                        "Memory index refresh storage or embedding profile unavailable."};
    if (request.provider != input.provider || request.limit < 1 || request.limit > 10000 ||
        input.generation.empty())
        return refused;
    auto id = memory::embedding_identity::from_configuration(
        memory::vectors::configuration(input.embedding));
    if (!id || !ensure_space(input, *id))
        return refused;
    RefreshBatch batch{std::move(request), {}, 0};
    auto proof = inspect(input, [&](sqlite3* data) {
        auto opened = db::open_read(input.root + "/memory/archive.sqlite3", l3::Stage::catalogue,
                                    observation_ms);
        auto* catalog = std::get_if<sqlite::Database>(&opened);
        if (!catalog)
            return false;
        auto space = memory::indexing::verify(data, catalog->get(), input, *id);
        if (!space || !space->available)
            return false;
        batch.dimension = space->dimension;
        return memory::indexing::collect(data, catalog->get(), batch) &&
               !db::close_read(std::move(*catalog));
    });
    if (!proof.ready)
        return refused;
    return batch;
}
ix::Receipt describe(ReviewProviderSelection input) noexcept {
    auto id = memory::embedding_identity::from_configuration(
        memory::vectors::configuration(input.embedding));
    auto space = id ? space_for(input, *id) : std::nullopt;
    if (!space)
        return {ix::Code::unconfirmed,
                input.provider,
                {},
                "Memory swap index profile observation unavailable."};
    if (!space->available)
        return {ix::Code::refused,
                input.provider,
                {},
                "Memory swap index provider identity differs from the committed profile."};
    return {ix::Code::completed,
            input.provider,
            ir::Json{{"profile", memory::indexing::profile(*id)}}.dump(),
            {}};
}
ix::Receipt apply(ReviewProviderSelection input, RefreshBatch batch, RefreshVectors vectors,
                  std::string error, bool swap) noexcept {
    std::optional<ir::Json> summary;
    auto proof = inspect(
        input,
        [&](sqlite3* data) {
            auto opened = db::open_read(input.root + "/memory/archive.sqlite3",
                                        l3::Stage::catalogue, observation_ms);
            auto* catalog = std::get_if<sqlite::Database>(&opened);
            if (!catalog)
                return false;
            summary = memory::indexing::publish(data, catalog->get(), input, std::move(batch),
                                                std::move(vectors), std::move(error));
            if (summary && swap)
                summary = memory::indexing::report(data, input, std::move(*summary));
            return summary && !db::close_read(std::move(*catalog));
        },
        true);
    if (!proof.ready || !summary)
        return {ix::Code::unconfirmed,
                input.provider,
                {},
                "Memory index refresh outcome unconfirmed; inspect provider before retrying."};
    return {ix::Code::completed, input.provider, summary->dump(), {}};
}
namespace change = memory::changes;
namespace mut = memory::mutation;
bool clean_runs(std::string root) noexcept {
    Descriptor base(::open(root.c_str(), directory_flags));
    Descriptor memory_dir(::openat(base.get(), "memory", directory_flags));
    if (!memory_dir.valid())
        return false;
    for (auto name : {"runs", "dry_runs"}) {
        Descriptor directory(::openat(memory_dir.get(), name, directory_flags));
        if (!directory.valid()) {
            if (errno == ENOENT)
                continue;
            return false;
        }
        struct stat info{};
        bool changed = false;
        if (::fstat(directory.get(), &info) ||
            !db::same_entry(memory_dir.get(), name, directory.get()) ||
            memory::retention::detail::remove_contents(directory.get(), info.st_dev, false,
                                                       changed) ||
            !db::same_entry(memory_dir.get(), name, directory.get()) ||
            ::unlinkat(memory_dir.get(), name, AT_REMOVEDIR) || directory.close())
            return false;
    }
    return !memory_dir.close() && !base.close();
}
mut::Reply mutate(ReviewProviderSelection input, mut::Request request,
                  ArchiveTokenizer tokenizer) noexcept {
    mut::Reply refused{mut::Evidence::not_started, input.provider, {}, {}, {}, {}};
    mut::Reply unknown{mut::Evidence::unconfirmed, input.provider, {}, {}, {}, {}};
    if (request.provider != input.provider || input.generation.empty())
        return refused;
    auto id = memory::embedding_identity::from_configuration(
        memory::vectors::configuration(input.embedding));
    if (!id)
        return refused;
    auto value = ir::Json::parse(request.payload, nullptr, false);
    if (value.is_discarded() || ir::validate_wire_json(value))
        return refused;
    bool check = request.action == mut::Action::check_forget;
    bool purge = request.action == mut::Action::purge;
    bool update = request.action == mut::Action::correct;
    if (check) {
        if (!value.is_string() || value == "")
            return refused;
    } else if (purge) {
        if (!value.is_array() || value.empty())
            return refused;
    } else {
        if (!update && request.action != mut::Action::commit)
            return refused;
        auto dto = change::request(std::move(value), update);
        if (!dto || !(*dto)["mutation_id"].is_string() || (*dto)["mutation_id"] == "")
            return refused;
        value = std::move(*dto);
    }
    if (!ensure_space(input, *id))
        return refused;
    std::optional<mut::Reply> result;
    bool entered = false;
    auto proof = inspect(
        input,
        [&](sqlite3* data) {
            auto opened = db::open_read(input.root + "/memory/archive.sqlite3",
                                        l3::Stage::catalogue, observation_ms);
            auto* catalog = std::get_if<sqlite::Database>(&opened);
            if (!catalog)
                return false;
            auto space = memory::indexing::verify(data, catalog->get(), input, *id);
            if (!space || !space->available)
                return false;
            if (check)
                result = change::result("ready", value.get<std::string>());
            else if (purge) {
                for (auto& item : value) {
                    if (!item.is_string())
                        return false;
                    auto deleted = memory::documents::one(
                        catalog->get(), "SELECT 'true' FROM deleted_memories WHERE document_id=?1",
                        item.get_ref<std::string const&>());
                    if (!deleted || deleted->is_null())
                        return false;
                }
                entered = true;
                for (auto& item : value)
                    if (!change::erase(data, item.get<std::string>()))
                        return false;
                result = change::result("ok", {}, {{"deleted", true}});
            } else {
                entered = true;
                result = change::write(data, catalog->get(), input.generation, *id,
                                       std::move(value), std::move(tokenizer), update);
            }
            return result && !db::close_read(std::move(*catalog));
        },
        true);
    if (!proof.ready || !result)
        return entered ? unknown : refused;
    if (purge && !clean_runs(input.root))
        return {mut::Evidence::applied, input.provider, {}, {}, {}, {}};
    return std::move(*result);
}
namespace review = memory::review_coordinator;
review::FacetReply review_effect(ReviewProviderSelection input, review::FacetRequest request,
                                 ArchiveTokenizer tokenize) noexcept {
    using Kind = review::FacetKind;
    using Code = review::FacetCode;
    if (request.provider != input.provider || request.batch.empty() || input.generation.empty())
        return change::unavailable("Memory review provider unavailable.");
    if (request.kind == Kind::validate_source)
        return {Code::refused, {}, {}, {}, {}, "Memory proposal source verification unavailable."};
    auto before = binding(input);
    if (!before.ready)
        return change::unavailable(before.code == ReviewBindingCode::refused
                                       ? "Memory review provider generation changed."
                                       : "Memory review committed storage unavailable.");
    bool commit = request.kind == Kind::commit;
    auto id = memory::embedding_identity::from_configuration(
        memory::vectors::configuration(input.embedding));
    if (commit && (!id || !ensure_space(input, *id)))
        return change::unavailable("Memory review provider embedding configuration unavailable.");
    auto result = change::unavailable();
    auto proof = inspect(
        input,
        [&](sqlite3* data) {
            if (!commit) {
                result = change::receipt(data, request.batch);
                return result.code != Code::unavailable;
            }
            auto opened = db::open_read(input.root + "/memory/archive.sqlite3",
                                        l3::Stage::catalogue, observation_ms);
            auto* catalog = std::get_if<sqlite::Database>(&opened);
            if (!catalog)
                return false;
            auto space = memory::indexing::verify(data, catalog->get(), input, *id);
            if (!space || !space->available)
                return false;
            result = change::commit_batch(data, catalog->get(), input.generation, *id,
                                          std::move(request), std::move(tokenize));
            return result.code != Code::unavailable && !db::close_read(std::move(*catalog));
        },
        commit);
    if (!proof.ready)
        return change::unavailable();
    return result;
}
namespace sf = memory::swap_facet;
sf::Reply generation(ReviewProviderSelection input, sf::Source source, sf::Request request,
                     ArchiveTokenizer tokenize) noexcept {
    using Kind = sf::Kind;
    auto fail = [&](std::string reason, sf::Code code = sf::Code::refused) {
        return sf::Reply{code, input.provider, {}, {}, {}, std::move(reason)};
    };
    if (input.root != source.root || input.provider != "sqlite_vec_l3" ||
        !db::generation_name(source.generation) || source.provider.empty() ||
        (!input.generation.empty() &&
         (input.generation != source.generation || input.provider != source.provider)) ||
        (request.kind == Kind::describe
             ? !request.candidate.empty()
             : !db::generation_name(request.candidate) || request.candidate == source.generation))
        return fail("Invalid physical generation request.");
    auto expected = request.kind == Kind::bind ? request.candidate : source.generation;
    auto head = l3::providers(input.root, Descriptor(::open(input.root.c_str(), directory_flags)),
                              observation_ms);
    auto* current = std::get_if<l3::ProviderSnapshot>(&head);
    if (!current || current->generation != expected ||
        current->provider != (request.kind == Kind::bind ? input.provider : source.provider))
        return fail("Physical generation head changed.");
    if (request.kind == Kind::lexical) {
        auto encoded =
            memory::candidate_index::archive(std::move(request.payload), std::move(tokenize));
        if (!encoded)
            return fail("Physical lexical contribution unavailable.", sf::Code::unconfirmed);
        return {sf::Code::complete, input.provider, request.candidate, {}, std::move(*encoded), {}};
    }
    if (request.kind != Kind::replay && !request.payload.empty())
        return fail("Unexpected physical generation payload.");
    memory::data::detail::Files live;
    if (live.open(input.root, expected, false) || live.source_lock() || live.close())
        return fail("Physical generation storage unavailable.");
    auto id = memory::embedding_identity::from_configuration(
        memory::vectors::configuration(input.embedding));
    if (!id)
        return fail("Physical generation embedding configuration unavailable.");
    input.generation = request.kind == Kind::describe ? source.generation : request.candidate;
    if (request.kind == Kind::bind) {
        auto proof = inspect(
            input,
            [&](sqlite3* data) {
                auto catalog = db::open_read(input.root + "/memory/archive.sqlite3",
                                             l3::Stage::catalogue, observation_ms);
                auto* opened = std::get_if<sqlite::Database>(&catalog);
                if (!opened)
                    return false;
                auto space = memory::indexing::verify(data, opened->get(), input, *id);
                auto config = change::configuration(input.embedding, *id);
                return space && space->available && !ir::validate_wire_json(config) &&
                       memory::indexing::execute(
                           data,
                           "INSERT OR REPLACE INTO memory_embedding_configuration VALUES(1,?1)",
                           {config.dump()}) &&
                       !db::close_read(std::move(*opened));
            },
            true);
        if (!proof.ready)
            return fail("Physical generation binding differs from committed identity.",
                        sf::Code::unconfirmed);
    } else if (request.kind != Kind::describe) {
        std::optional<ir::Json> replay;
        if (request.kind == Kind::replay) {
            replay = ir::Json::parse(request.payload, nullptr, false);
            if (!replay->is_array())
                return fail("Invalid physical replay documents.");
        } else if (request.kind != Kind::prepare)
            return fail("Invalid physical generation request.");
        if (!memory::candidate_index::prepare(input, std::move(source), *id, std::move(replay),
                                              std::move(tokenize)))
            return fail("Physical generation operation unconfirmed; inspect before resuming.",
                        sf::Code::unconfirmed);
    }
    return {sf::Code::complete,
            input.provider,
            input.generation,
            memory::indexing::profile(*id).dump(),
            {},
            {}};
}
constexpr ReviewImageV1 image{sizeof(ReviewImageV1),
                              memory::offline::check,
                              memory::offline::merge,
                              memory::offline::identity,
                              memory::offline::prepare,
                              memory::offline::pending,
                              memory::offline::collect,
                              memory::offline::publish,
                              memory::offline::search,
                              generation,
                              review_effect,
                              mutate,
                              describe,
                              prepare,
                              apply,
                              embedding_input,
                              binding,
                              search,
                              exact};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::bootstrap::ReviewImageV1 const*
pal_review_image_v1() noexcept {
    return &image;
}
