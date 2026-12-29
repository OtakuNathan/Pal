#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "dreaming_batch_plan.hpp"
#include "dreaming_index.hpp"
#include "revision_terms.hpp"
#include "../history/revision_archive.hpp"
#include "../history/generation_data.hpp"
#include "dreaming_run.hpp"
#include "dreaming_catalog.hpp"
#include "dreaming_neighbors.hpp"
#include "dreaming_cache.hpp"
#include "dreaming_plan.hpp"
#include "dreaming_frontier.hpp"
#include "dreaming_request.hpp"
#include "dreaming_projection.hpp"
#include "dreaming_image.hpp"
#include "pal_native/text_trim.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <set>
#include <map>
namespace pal::native_v1::dreaming {
using J = nlohmann::json;
static J field(J const* row, char const* key) noexcept {
    auto it = row->find(key);
    return it == row->end() ? J(nullptr) : *it;
}
static std::string str(J const* row, char const* key) noexcept {
    auto it = row->find(key);
    return it != row->end() && it->is_string() ? it->get<std::string>() : std::string{};
}
static bool present(J const* x) noexcept {
    if (x->is_null())
        return false;
    if (x->is_boolean())
        return x->get<bool>();
    if (x->is_number())
        return x->get<double>() != 0;
    return x->is_string() ? !x->get_ptr<const std::string*>()->empty() : !x->empty();
}
static bool populated_field(J const* row, char const* key) noexcept {
    auto it = row->find(key);
    return it != row->end() && present(&*it);
}
static std::string event(J const* doc) noexcept {
    auto payload = field(doc, "payload");
    auto id = field(&payload, "event_id");
    if (!present(&id))
        wire_json::replace(&id, field(&payload, "source_event_id"));
    if (!id.is_string())
        return {};
    auto value = id.get<std::string>();
    return text::strip(value).empty() ? std::string{} : value;
}
static Receipt invalid(std::string reason) noexcept {
    return {Status::invalid, transfer::move(reason)};
}
static Receipt invoke(Action action, std::string body) noexcept;
static Receipt apply_review(J input) noexcept {
    auto* batches = &input["batches"];
    if (!batches->is_array() || !input["terms"].is_object())
        return invalid("invalid reviewed batch");
    std::vector<bootstrap::ReviewedMerge> entries;
    auto replacements = J::array();
    for (auto group = (*batches).begin(); group != (*batches).end(); ++group) {
        if (!group->is_object())
            return invalid("invalid reviewed cluster");
        auto plan = invoke(Action::writes, group->dump());
        if (plan.status != Status::ok)
            return plan;
        auto writes = J::parse(plan.text, nullptr, false);
        if (!writes.is_array())
            return invalid("invalid reviewed writes");
        std::map<std::string, uint64_t> versions;
        for (auto doc_it = ((*group)["cluster"]["members"]).begin();
             doc_it != ((*group)["cluster"]["members"]).end(); ++doc_it) {
            auto* doc = &*doc_it;
            if (!(*doc)["content_revision"].is_number_unsigned())
                return invalid("missing review revision");
            versions.emplace(str(doc, "document_id"), (*doc)["content_revision"].get<uint64_t>());
        }
        for (auto row = writes.begin(); row != writes.end(); ++row) {
            bootstrap::ReviewedMerge item{
                (*row)["request"].dump(), (*row)["revision"].get<uint64_t>(), {}};
            auto* refs = &(*row)["request"]["payload"]["source_refs"];
            for (auto key = (*refs).begin(); key != (*refs).end(); ++key) {
                auto entry = versions.find(key->get<std::string>());
                if (entry == versions.end())
                    return invalid("unknown review source");
                item.sources.emplace_back(entry->first, entry->second);
            }
            entries.push_back(transfer::move(item));
            replacements.push_back({{"source_refs", *refs}});
        }
    }
    if (entries.empty())
        return {Status::ok, "[]"};
    auto image = index::load(&input);
    if (!image)
        return index::failure("Dreaming SQLite image unavailable");
    auto tokens = index::tokenizer(std::exchange(input["terms"], {}));
    auto ids = image->private_merge(transfer::move(entries), transfer::move(tokens));
    if (!ids || ids->size() != replacements.size())
        return index::failure(
            "Dreaming private merge unconfirmed; verify candidate source revisions");
    for (size_t i = 0; i < ids->size(); ++i)
        wire_json::put(&replacements[i], "new_ref", std::exchange((*ids)[i], {}));
    return {Status::ok, replacements.dump()};
}
static Receipt transform(Action, J) noexcept;
static Receipt model_policy(Action action, J input) noexcept {
    using Count = std::uint64_t;
    auto number = [request = &input](const char* key) {
        return request->contains(key) && (*request)[key].is_number_unsigned();
    };
    auto decision = [](bool yes) { return Receipt{Status::ok, yes ? "true" : "false"}; };
    if (action == Action::policy)
        return request::policy(transfer::move(input));
    if (action == Action::fits) {
        if (!input["ready"].is_boolean() || !number("input") || !number("output") ||
            !number("user") || !number("system") ||
            (!input["overhead"].is_null() && !number("overhead")))
            return invalid("invalid dreaming token budget");
        if (input["ready"] == false)
            return decision(false);
        auto material = input["input"].get<Count>(), output = input["output"].get<Count>();
        if (input["estimated"].is_null()) {
            // Character estimates are half tokens. Compare in doubled units to
            // preserve odd lengths and avoid rounding at the exact limit.
            auto user = input["user"].get<Count>(), system = input["system"].get<Count>();
            return decision(user <= output && system <= output - user &&
                            user / 2 + user % 2 <= material);
        }
        if (!number("estimated"))
            return invalid("invalid dreaming token estimate");
        // An exact measurement needs the empty prompt cost once per request shape.
        if (input["overhead"].is_null())
            return {Status::ok, "null"};
        auto total = input["estimated"].get<Count>(), overhead = input["overhead"].get<Count>();
        return decision(total <= output / 2 && material >= 32 &&
                        total - std::min(total, overhead) <= material - 32);
    }
    if (action == Action::review) {
        auto approved = batch::approval(&input);
        if (!approved)
            return invalid("invalid independent review");
        return decision(*approved);
    }
    auto checked = batch::prepare(std::exchange(input["clusters"], {}),
                                  std::exchange(input["results"], {}), Action::validate);
    if (std::holds_alternative<Receipt>(checked))
        return std::get<Receipt>(transfer::move(checked));
    return {Status::ok, {}};
}
batch::Prepared batch::prepare(J clusters, J results, Action operation) noexcept {
    Candidates candidates;
    if (!clusters.is_array() || clusters.empty() || !results.is_array() ||
        clusters.size() != results.size())
        return invalid("batch must return each supplied cluster exactly once");
    std::map<std::string, J> indexed;
    for (auto result = results.begin(); result != results.end(); ++result) {
        auto id = str(&*result, "cluster_id");
        if (id.empty() || !indexed.emplace(transfer::move(id), std::exchange(*result, {})).second)
            return invalid("batch must return each supplied cluster exactly once");
    }
    for (auto cluster = clusters.begin(); cluster != clusters.end(); ++cluster) {
        auto match = indexed.extract(str(&*cluster, "cluster_id"));
        if (match.empty())
            return invalid("batch must return each supplied cluster exactly once");
        J row = J::object();
        wire_json::put(&row, "cluster", std::exchange(*cluster, {}));
        wire_json::put(&row, "result", std::exchange(match.mapped(), {}));
        auto validation = transform(operation, transfer::move(row));
        if (validation.status != Status::ok)
            return validation;
        if (operation == Action::enrich) {
            auto candidate = J::parse(validation.text, nullptr, false);
            if (!candidate.is_object())
                return Receipt{Status::unavailable, "invalid enriched Dreaming candidate"};
            candidates.push_back(transfer::move(candidate));
        }
    }
    return candidates;
}
// One SQLite statement observes the head, optional private generation and
// tombstones at the same revision. No transaction survives a model await.
static Receipt source_guard(J request) noexcept {
    auto root = str(&request, "root");
    auto* refs = &request["refs"];
    if (!root.starts_with('/') || root.find('\0') != root.npos || !refs->is_array() ||
        !request["expected"].is_string() || !request["candidate"].is_string())
        return invalid("invalid Dreaming source guard");
    for (auto ref = refs->cbegin(); ref != refs->cend(); ++ref)
        if (!plan::id(&*ref))
            return invalid("invalid Dreaming source guard");
    auto db = cache::open(root + "/memory/archive.sqlite3", false);
    if (!db)
        return {Status::unavailable, "Dreaming source catalogue unavailable"};
    auto statement = cache::prepare(db.get(), R"sql(
    SELECT h.generation_id
      FROM memory_head h JOIN generations g ON g.generation_id=h.generation_id
      LEFT JOIN generation_bindings b ON b.generation_id=h.generation_id
     WHERE h.singleton=1 AND g.published_at IS NOT NULL AND g.retired_at IS NULL AND g.collected=0
       AND COALESCE(b.provider_id,'sqlite_vec_l3')='sqlite_vec_l3'
       AND (?1='' OR h.generation_id=?1)
       AND (?2='' OR EXISTS (SELECT 1 FROM generations WHERE generation_id=?2
                              AND published_at IS NULL AND retired_at IS NULL AND collected=0))
       AND NOT EXISTS (SELECT 1 FROM json_each(?3) r
                         JOIN deleted_memories d ON d.document_id=r.value)
  )sql");
    auto code = cache::step(statement.get(),
                            {str(&request, "expected"), str(&request, "candidate"), refs->dump()});
    if (code == SQLITE_DONE)
        return {Status::unavailable, "Dreaming source changed or review input withdrawn"};
    if (code != SQLITE_ROW)
        return {Status::unavailable,
                "Dreaming source check failed (sqlite " + std::to_string(code) + ")"};
    auto head = sqlite::column_text(statement.get(), 0);
    if (!head.value || head.value->empty() || sqlite3_step(statement.get()) != SQLITE_DONE)
        return {Status::unavailable, "invalid Dreaming source head"};
    return {Status::ok, std::exchange(*head.value, {})};
}
static Receipt revisions(Action action, J request) noexcept {
    namespace archive = memory::revision_archive;
    namespace terms = memory::revision_terms;
    auto root = str(&request, "root"), source = str(&request, "source"),
         stamp = str(&request, "time");
    if (!root.starts_with('/') || source.empty())
        return invalid("invalid Dreaming archive identity");
    auto failure = [](archive::Receipt result) {
        return Receipt{Status::unavailable,
                       "Dreaming revision archive failed " + J{{"stage", result.stage},
                                                               {"system", result.system},
                                                               {"sqlite", result.sqlite},
                                                               {"cleanup", result.cleanup},
                                                               {"extent", result.extent}}
                                                                 .dump()};
    };
    auto snapshot = archive::run(root, static_cast<unsigned>(archive::Operation::unarchived),
                                 source, "null", stamp, "sqlite_vec_l3");
    if (snapshot.stage != archive::Stage::complete || snapshot.system || snapshot.sqlite ||
        snapshot.cleanup || snapshot.extent != archive::Extent::not_applied)
        return failure(transfer::move(snapshot));
    // Only detached lexical fields cross the tokenizer boundary. Recheck the
    // snapshot after tokenization and again inside the archive write transaction.
    auto payload = J(transfer::move(snapshot).rows).dump();
    auto fingerprint = plan::sha256(payload);
    if (fingerprint.empty())
        return plan::digest_failure();
    auto projection = terms::prepare(transfer::move(payload));
    if (!projection)
        return invalid("invalid Dreaming revision rows");
    if (action == Action::revision_terms) {
        J texts = J::array();
        for (auto text = projection->texts.begin(); text != projection->texts.end(); ++text)
            if (!memory::search_terms::ascii_terms(*text->get_ptr<std::string const*>()))
                texts.push_back(text->get<std::string>());
        return {Status::ok,
                J{{"fingerprint", fingerprint}, {"texts", transfer::move(texts)}}.dump()};
    }
    if (fingerprint != str(&request, "fingerprint"))
        return {Status::unavailable, "Dreaming revisions changed during tokenization"};
    if (!request["terms"].is_object())
        return invalid("missing Dreaming revision terms");
    auto encoded = terms::finish(*transfer::move(projection),
                                 index::tokenizer(std::exchange(request["terms"], {})));
    if (!encoded)
        return invalid("invalid Dreaming revision terms");
    auto flushed = archive::run(root, static_cast<unsigned>(archive::Operation::flush), source,
                                *transfer::move(encoded), stamp, "sqlite_vec_l3");
    if (flushed.stage != archive::Stage::complete || flushed.system || flushed.sqlite ||
        flushed.cleanup || flushed.extent != archive::Extent::committed)
        return failure(transfer::move(flushed));
    return {Status::ok, {}};
}
static Receipt preview_candidate(J request) noexcept {
    namespace archive = memory::revision_archive;
    namespace catalog = memory::catalogue;
    namespace data = memory::data;
    auto root = str(&request, "root"), key = str(&request, "preview"),
         source = str(&request, "source"), stamp = str(&request, "time");
    if (!root.starts_with('/') || root.find('\0') != root.npos || key.size() != 32 ||
        key.find_first_not_of("0123456789abcdef") != key.npos || source.empty() || stamp.empty() ||
        stamp.find('\0') != stamp.npos)
        return invalid("invalid Dreaming preview identity");
    auto target = root + "/memory/dry_runs/" + key;
    auto failure = [](std::string operation, auto result) {
        return Receipt{Status::unavailable, "Dreaming preview " + operation + " failed " +
                                                J{{"stage", result.stage},
                                                  {"system", result.system},
                                                  {"sqlite", result.sqlite},
                                                  {"cleanup", result.cleanup}}
                                                    .dump()};
    };
    // A dry run never publishes a head. Its one private candidate and catalogue
    // are exclusive to the new run directory, even if an earlier attempt failed.
    persistence::Descriptor directory(::pal::native_v1::posix::open_file(
        target.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!directory.valid() || ::mkdirat(directory.get(), "memory", 0700) ||
        ::mkdirat(directory.get(), "memory/generations", 0700))
        return {Status::unavailable,
                "Dreaming preview directory creation failed " + std::to_string(errno)};
    if (auto code = directory.close())
        return {Status::unavailable,
                "Dreaming preview directory close failed " + std::to_string(code)};
    auto init = catalog::initialize(target);
    if (init.stage != catalog::Stage::complete || init.extent != catalog::Extent::committed ||
        init.cleanup || init.head)
        return failure("catalogue", transfer::move(init));
    auto copy = data::run(root, static_cast<unsigned>(data::Operation::workspace_snapshot), source,
                          key, 0, stamp, data::Workspace::private_preview);
    if (copy.stage != data::Stage::complete || copy.cleanup || !copy.created ||
        copy.candidate != data::Extent::committed)
        return failure("copy", transfer::move(copy));
    auto refs = archive::run(root, static_cast<unsigned>(archive::Operation::deleted_refs), "",
                             "null", stamp);
    if (refs.stage != archive::Stage::complete || refs.cleanup)
        return failure("deletions", transfer::move(refs));
    auto inherited = archive::run(target, static_cast<unsigned>(archive::Operation::inherit), "",
                                  J(transfer::move(refs).rows).dump(), stamp);
    if (inherited.stage != archive::Stage::complete || inherited.cleanup ||
        inherited.extent != archive::Extent::committed)
        return failure("inheritance", transfer::move(inherited));
    {
        auto db = cache::open(target + "/memory/archive.sqlite3", true);
        if (!db)
            return {Status::unavailable, "Dreaming private catalogue unavailable"};
        if (auto code = data::detail::reserve(db.get(), "preview", stamp); code != SQLITE_OK)
            return {Status::unavailable,
                    "Dreaming preview reservation failed " + std::to_string(code)};
    }
    J location{{"root", target}, {"generation", "preview"}};
    auto image = index::load(&location);
    if (!image)
        return {Status::unavailable, "Dreaming SQLite image unavailable"};
    auto purge = image->private_check({bootstrap::PrivateCheck::purge_preview, {}, {}});
    if (!purge.accepted)
        return {Status::unavailable, transfer::move(purge).diagnostic};
    return {Status::ok, "preview"};
}
static Receipt generation_receipt(Action action, J request) noexcept {
    namespace data = memory::data;
    auto root = str(&request, "root"), source = str(&request, "source");
    if (!root.starts_with('/') || root.find('\0') != root.npos || source.empty())
        return invalid("invalid Dreaming source");
    auto op = data::Operation::digest;
    std::string destination;
    if (action == Action::reserve) {
        destination.assign(str(&request, "candidate"));
        op = data::Operation::reserve_snapshot;
    }
    auto receipt = data::run(root, static_cast<unsigned>(op), transfer::move(source),
                             transfer::move(destination), 0, str(&request, "time"));
    if (receipt.stage != data::Stage::complete || receipt.cleanup ||
        (op == data::Operation::digest ? receipt.digest.size() != 64
                                       : receipt.candidate != data::Extent::committed) ||
        (op == data::Operation::reserve_snapshot && receipt.catalogue != data::Extent::committed))
        return {Status::unavailable,
                "Dreaming generation operation failed " + J{{"stage", receipt.stage},
                                                            {"system", receipt.system},
                                                            {"sqlite", receipt.sqlite},
                                                            {"crypto", receipt.crypto},
                                                            {"cleanup", receipt.cleanup},
                                                            {"catalogue", receipt.catalogue},
                                                            {"candidate", receipt.candidate}}
                                                              .dump()};
    return {Status::ok,
            J{{"cursor", receipt.cursor}, {"digest", transfer::move(receipt).digest}}.dump()};
}
// Decide the complete batch against one consistent view of the cache.
// The detached receipt is consumed only after the read transaction closes.
static Receipt pending(J input) noexcept {
    auto* rows = &input["rows"];
    if (!plan::id(&input["path"]) || !rows->is_array())
        return cache::invalid();
    if (rows->empty())
        return {Status::ok, "[]"};
    auto db = cache::open(input["path"].get<std::string>(), false);
    if (!db || sqlite3_exec(db.get(), "BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK)
        return cache::failure();
    auto orders = J::array();
    std::set<std::string> seen;
    for (auto row_it = (*rows).begin(); row_it != (*rows).end(); ++row_it) {
        auto row = std::exchange(*row_it, {});
        if (!row.is_object() || !plan::id(&row["key"]) || !row["cluster"].is_object())
            return cache::invalid();
        auto name = str(&row["cluster"], "cluster_id");
        if (name.empty() || !seen.insert(name).second)
            return cache::invalid();
        auto cached = cache::lookup(db.get(), row["key"].get<std::string>());
        if (cached.status != Status::ok)
            return {cached.status, std::exchange(cached.text, {})};
        if (!cached.text.empty()) {
            wire_json::put(&row, "result", J::parse(cached.text, nullptr, false));
            auto check = transform(Action::validate, transfer::move(row));
            if (check.status != Status::ok)
                return {check.status, std::exchange(check.text, {})};
            orders.push_back({{"cached", transfer::move(cached).text}});
            continue;
        }
        auto disposition = transform(Action::classify, row);
        if (disposition.status != Status::ok)
            return {disposition.status, std::exchange(disposition.text, {})};
        std::vector<std::string> refs;
        auto* members = &row["cluster"]["members"];
        for (auto doc = members->cbegin(); doc != members->cend(); ++doc)
            refs.push_back(str(&*doc, "document_id"));
        if (disposition.text.empty()) {
            J group{{"cluster_id", transfer::move(name)},
                    {"kind", row["cluster"]["kind"]},
                    {"refs", transfer::move(refs)}};
            orders.push_back({{"group", transfer::move(group)}});
        } else
            orders.push_back(
                {{"result", batch::keep_result(transfer::move(name), transfer::move(refs),
                                               transfer::move(disposition).text)},
                 {"record", {{"no_changes", true}}}});
    }
    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
        return cache::failure();
    return {Status::ok, orders.dump()};
}
static Receipt invoke(Action action, std::string body) noexcept {
    if (action == Action::project_documents || action == Action::project_clusters)
        return projection::project(action, transfer::move(body));
    auto input = J::parse(body, nullptr, false);
    if (!input.is_object())
        return invalid("invalid dreaming request");
    if (action == Action::fingerprints)
        return projection::fingerprints(transfer::move(input));
    if (action == Action::pending)
        return pending(transfer::move(input));
    if (action == Action::profile)
        return request::profile(transfer::move(input));
    if (action == Action::completion)
        return request::completion(transfer::move(input));
    if (action == Action::catalogue)
        return catalog::apply(transfer::move(input));
    if (action == Action::preview_candidate)
        return preview_candidate(transfer::move(input));
    if (action == Action::revision_terms || action == Action::flush_revisions)
        return revisions(action, transfer::move(input));
    if (action == Action::source_guard)
        return source_guard(transfer::move(input));
    if (action == Action::reserve || action == Action::evidence)
        return generation_receipt(action, transfer::move(input));
    if (action == Action::lookup || action == Action::save)
        return cache::dispatch(action, transfer::move(input));
    if (action == Action::scheduled || action == Action::record || action == Action::reject)
        return run::apply(action, transfer::move(input));
    if (action == Action::merge)
        return apply_review(transfer::move(input));
    if (action == Action::index || action == Action::snapshot || action == Action::enqueue ||
        action == Action::verify)
        return index::execute(action, transfer::move(input));
    if (action == Action::discover)
        return neighbors::discover_all(transfer::move(input));
    if (action == Action::seed)
        return plan::seed(transfer::move(input));
    if (action == Action::tree)
        return plan::tree(transfer::move(input));
    if (action == Action::finish_review)
        return frontier::finish(transfer::move(input));
    if (action == Action::frontier)
        return frontier::reduce(transfer::move(input));
    if (action == Action::policy || action == Action::fits || action == Action::batch ||
        action == Action::review)
        return model_policy(action, transfer::move(input));
    return transform(action, transfer::move(input));
}
static Receipt transform(Action action, J input) noexcept {
    auto cluster = field(&input, "cluster");
    auto kind = str(&cluster, "kind");
    auto members = field(&cluster, "members");
    if ((kind != "fact" && kind != "case") || !members.is_array() || members.empty() ||
        str(&cluster, "cluster_id").empty())
        return invalid("invalid dreaming cluster");
    std::map<std::string, J> docs;
    std::set<std::string> events;
    bool pair = false;
    for (auto doc = members.begin(); doc != members.end(); ++doc) {
        auto id = str(&*doc, "document_id");
        if (id.empty() || str(&*doc, "document_kind") != kind || !doc->contains("scope"))
            return invalid("invalid dreaming member");
        if (kind == "case") {
            auto key = event(&*doc);
            if (!key.empty() && !events.insert(transfer::move(key)).second)
                pair = true;
        }
        if (!docs.emplace(transfer::move(id), std::exchange(*doc, {})).second)
            return invalid("duplicate dreaming member");
    }
    if (action == Action::classify) {
        if (kind == "case" && !pair)
            return {
                Status::ok,
                "No shared explicit event identity; similar incident descriptions remain separate"};
        if (docs.size() < 2)
            return {Status::ok, "No duplicate candidate in this group"};
        return {Status::ok, {}};
    }
    if (action != Action::validate && action != Action::enrich && action != Action::writes)
        return {Status::unavailable, "unknown dreaming action"};
    auto result = field(&input, "result");
    if (str(&result, "cluster_id") != str(&cluster, "cluster_id"))
        return invalid("unknown cluster id");
    auto keep = field(&result, "keep_refs"), merges = field(&result, "merges");
    if (!keep.is_array() || !merges.is_array())
        return invalid("invalid dreaming result");
    std::set<std::string> assigned;
    bool coverage = true;
    for (auto key = keep.cbegin(); key != keep.cend(); ++key) {
        if (!key->is_string())
            return invalid("invalid dreaming reference");
        auto id = key->get<std::string>();
        if (!docs.contains(id) || !assigned.insert(id).second)
            coverage = false;
    }
    for (auto merge = merges.cbegin(); merge != merges.cend(); ++merge) {
        auto refs = field(&*merge, "source_refs"), entry = field(&*merge, "entry");
        if (!refs.is_array() || refs.size() < 2 || !entry.is_object())
            return invalid("invalid dreaming merge");
        std::set<J> identities, canonical;
        std::set<std::string> shared;
        std::set<std::string> populated;
        constexpr const char* star[] = {"situation_text", "task_text", "action_text",
                                        "result_text"};
        for (auto key = refs.cbegin(); key != refs.cend(); ++key) {
            auto id = key->is_string() ? key->get<std::string>() : std::string{};
            auto it = docs.find(id);
            if (it == docs.end())
                return invalid("merge includes a reference or an unknown primary member");
            if (!assigned.insert(id).second)
                coverage = false;
            auto const* doc = &it->second;
            identities.insert(J::array({field(doc, "scope"), field(doc, "task_id")}));
            auto canonical_key = field(doc, "canonical_key");
            if (present(&canonical_key))
                canonical.insert(transfer::move(canonical_key));
            if (kind == "case") {
                shared.insert(event(doc));
                auto payload = field(doc, "payload");
                for (auto name : star)
                    if (populated_field(&payload, name))
                        populated.insert(name);
            }
        }
        if (identities.size() != 1)
            return invalid("merge crosses kind, scope or task identity");
        if (canonical.size() > 1)
            return invalid("merge contains conflicting canonical identities");
        if (kind == "case") {
            if (shared.size() != 1 || shared.contains(""))
                return invalid(
                    "case merge requires one shared explicit event identity on every source");
            for (auto name : star)
                if (populated.contains(name) && text::strip(str(&entry, name)).empty())
                    return invalid("case merge dropped a populated STAR field");
        } else
            for (auto name : star)
                if (populated_field(&entry, name))
                    return invalid("fact merge contains case fields");
    }
    if (!coverage || assigned.size() != docs.size())
        return invalid("every primary member must be accounted for exactly once");
    if (action == Action::validate)
        return {Status::ok, {}};
    auto writes = J::array();
    for (auto merge = merges.begin(); merge != merges.end(); ++merge) {
        auto* refs = &(*merge)["source_refs"];
        auto* entry = &(*merge)["entry"];
        auto const* first = &docs.find(refs->front().get<std::string>())->second;
        if (action == Action::enrich) {
            std::set<std::string> topics, seen;
            std::string text;
            auto extend = [text = &text, seen = &seen, topics = &topics](J const* item) {
                auto raw = item->find("search_text"), tags = item->find("topics");
                if (raw == item->end() || !raw->is_string() || tags == item->end() ||
                    !tags->is_array())
                    return false;
                auto const* part = raw->get_ptr<const std::string*>();
                if (seen->insert(*part).second) {
                    if (seen->size() > 1)
                        *text += '\n';
                    *text += *part;
                }
                for (auto tag = (*tags).cbegin(); tag != (*tags).cend(); ++tag) {
                    if (!tag->is_string())
                        return false;
                    topics->insert(tag->get<std::string>());
                }
                return true;
            };
            if (!extend(entry))
                return invalid("invalid merged retrieval fields");
            for (auto key = (*refs).cbegin(); key != (*refs).cend(); ++key)
                if (!extend(&docs.find(key->get<std::string>())->second))
                    return {Status::unavailable, "invalid source retrieval fields"};
            wire_json::put(entry, "search_text", transfer::move(text));
            wire_json::put(entry, "topics", topics);
            continue;
        }
        auto payloads = J::object();
        J canonical = nullptr;
        uint64_t revision = 0;
        for (auto key = (*refs).cbegin(); key != (*refs).cend(); ++key) {
            auto ref = key->get<std::string>();
            auto const* doc = &docs.find(ref)->second;
            auto version = field(doc, "content_revision");
            if (!version.is_number_unsigned() || version.get<uint64_t>() >= uint64_t(INT64_MAX) ||
                !doc->contains("payload"))
                return invalid("invalid Dreaming source revision or payload");
            revision = std::max(revision, version.get<uint64_t>());
            auto binding = field(doc, "canonical_key");
            if (present(&binding))
                wire_json::replace(&canonical, transfer::move(binding));
            wire_json::put(&payloads, ref, field(doc, "payload"));
        }
        J payload = {{"source_refs", *refs}, {"source_payloads", transfer::move(payloads)}};
        if (kind == "case")
            wire_json::put(&payload, "event_id", event(first));
        wire_json::put(entry, "kind", kind);
        wire_json::put(entry, "scope", field(first, "scope"));
        wire_json::put(entry, "task_id", field(first, "task_id"));
        wire_json::put(entry, "canonical_key", transfer::move(canonical));
        wire_json::put(entry, "payload", transfer::move(payload));
        writes.push_back({{"request", std::exchange(*entry, {})}, {"revision", revision + 1}});
    }
    if (action == Action::writes)
        return {Status::ok, writes.dump()};
    wire_json::put(&result, "merges", transfer::move(merges));
    return {Status::ok, result.dump()};
}
// Keep only the shared reader lock across model awaits. The catalogue and
// database handles used by individual operations are never retained here.
class Reader final {
    persistence::Descriptor reader_;

  public:
    explicit Reader(persistence::Descriptor lock) noexcept : reader_(transfer::move(lock)) {}
    Receipt close() noexcept {
        if (auto error = reader_.close())
            return {Status::unavailable, "Dreaming reader release failed " + std::to_string(error)};
        return {Status::ok, {}};
    }
};
static PinResult pin_candidate(std::string body) noexcept {
    auto input = J::parse(body, nullptr, false);
    if (!input.is_object())
        return invalid("invalid Dreaming pin");
    auto root = str(&input, "root"), candidate = str(&input, "candidate");
    if (!root.starts_with('/') || root.find('\0') != root.npos ||
        !memory::catalogue::detail::identifier(candidate) ||
        !memory::catalogue::detail::identifier(str(&input, "expected")))
        return invalid("invalid Dreaming pin identity");
    memory::data::detail::Files files;
    auto error = files.open(transfer::move(root), candidate, false);
    if (!error)
        error = files.source_lock();
    auto reader = files.reader.take();
    auto cleanup = files.close();
    if (error || cleanup)
        return Receipt{Status::unavailable, "Dreaming candidate pin failed " +
                                                std::to_string(error) + " cleanup " +
                                                std::to_string(cleanup)};
    // Recheck the catalogue after locking so collection or publication that
    // won the race cannot leave the caller holding a stale descriptor.
    auto checked = source_guard(transfer::move(input));
    if (checked.status != Status::ok)
        return checked;
    auto pin = storage::try_opaque<Reader>(transfer::move(reader));
    if (!pin)
        return Receipt{Status::unavailable, "Dreaming candidate pin allocation failed"};
    return pin;
}
extern "C" __attribute__((visibility("default"))) const Contract* pal_dreaming_v5() noexcept {
    static constexpr Contract table{contract_version,
                                    sizeof(Contract),
                                    invoke,
                                    batch::make_plan,
                                    pin_candidate,
                                    [](batch::Plan* plan, std::string wire) noexcept {
                                        return plan->resume(transfer::move(wire));
                                    },
                                    [](Reader* pin) noexcept { return pin->close(); }};
    return &table;
}
}
