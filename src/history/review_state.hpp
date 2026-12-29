#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "memory_proposals.hpp"
#include "pal_native/json_tokens.hpp"
#include <limits>
#include <set>
#include <vector>
#define SM_DEF "review_state_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::memory::review_state {
using Json = ir::Json;
using Phase = jacquard::ReviewStatePhase;
using S = Phase::State;
using E = Phase::Event;
enum class Code { ok, refused, malformed, invalid_version };
struct Reply {
    Code code = Code::ok;
    std::string diagnostic{}, state{};
    bool submit = false;
};
struct OwnerIdentity {
    bool present;
    std::string endpoint, chat, thread, user;
    bool user_bound;
};
struct OwnerCheck {
    OwnerIdentity saved, incoming;
};
struct PendingCandidate {
    bool completed;
    OwnerIdentity owner;
};
struct PendingQuery {
    OwnerIdentity incoming;
    std::vector<PendingCandidate> candidates;
};
struct Action {
    std::string revision, operation, candidate, field;
    std::optional<std::string> value{};
};
struct SourceRecord {
    // Only decision-relevant fields enter the strict numeric domain.
    Json policy;
    std::string raw;
};
struct State {
    Json value;
    S phase;
    std::uint64_t revision;
    std::string source_json;
    std::optional<std::string> provider_result_json;
};
inline Reply refused(std::string reason) {
    return {Code::refused, transfer::move(reason)};
}
inline Reply malformed() {
    return {Code::malformed, "invalid durable memory review state"};
}
inline std::optional<S> target(S state, E event) noexcept {
    auto edges = Phase::edges();
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == state && edges[i].event == event)
            return edges[i].to;
    return {};
}
inline std::string_view spelling(S value) noexcept {
    switch (value) {
    case S::Reviewing:
        return "reviewing";
    case S::Authorized:
        return "authorized";
    case S::Failed:
        return "failed";
    case S::Completed:
        return "completed";
    case S::COUNT:
        break;
    }
    return "";
}
inline std::optional<S> phase(std::string value) {
    for (auto phase : {S::Reviewing, S::Authorized, S::Failed, S::Completed})
        if (value == spelling(phase))
            return phase;
    return {};
}
inline bool field(Json const* value, char const* name, Json::value_t type) {
    auto found = value->find(name);
    return found != value->end() && found->type() == type;
}
inline bool strings(Json const* value) {
    if (!value->is_array())
        return false;
    for (auto item = value->cbegin(); item != value->cend(); ++item)
        if (!item->is_string())
            return false;
    return true;
}
inline std::optional<Json> parsed(std::string raw) {
    auto result = ir::parse_json(raw);
    if (std::holds_alternative<Json>(result))
        return std::get<Json>(transfer::move(result));
    return {};
}
inline std::optional<SourceRecord> source_record(std::string input) {
    auto split = ir::split_json_object_strict(input);
    auto* members = std::get_if<ir::JsonObjectMembers>(&split);
    if (!members)
        return {};
    SourceRecord source{Json::object(), "{"};
    bool first = true;
    for (auto member = (*members).begin(); member != (*members).end(); ++member) {
        if (member->key == "task_id" || member->key == "source_kind" ||
            member->key == "normalization_diagnostics" || member->key == "memory_refs") {
            auto value = parsed(member->value);
            if (!value || (member->key == "memory_refs" && !strings(&*value)))
                return {};
            wire_json::put(&source.policy, member->key, *transfer::move(value));
        } else if (member->key == "source_dependencies") {
            // Presence alone requires verification by the original producer.
            wire_json::put(&source.policy, member->key, true);
        }
        if (!first)
            source.raw += ',';
        first = false;
        source.raw += Json(member->key).dump();
        source.raw += ':';
        source.raw += member->value;
    }
    source.raw += '}';
    return source;
}
// Both the object and member lexemes are already validated. Compose by
// decoded key identity, never by text search or an injected sentinel.
inline std::string with_raw_members(Json object, ir::JsonObjectMembers members) {
    std::string result = "{";
    bool first = true;
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!first)
            result += ',';
        first = false;
        result += Json(it.key()).dump();
        result += ':';
        auto found = std::ranges::find(members, it.key(), &ir::JsonObjectMember::key);
        result += found == members.end() ? it->dump() : found->value;
    }
    result += '}';
    return result;
}
inline std::string with_raw_member(Json object, std::string key, std::string raw) {
    ir::JsonObjectMembers members;
    members.push_back({transfer::move(key), transfer::move(raw)});
    return with_raw_members(transfer::move(object), transfer::move(members));
}
inline std::optional<std::string> opaque_object(std::string input) {
    auto split = ir::split_json_object_strict(input);
    auto* members = std::get_if<ir::JsonObjectMembers>(&split);
    if (!members)
        return {};
    Json shell = Json::object();
    for (auto member = (*members).cbegin(); member != (*members).cend(); ++member)
        wire_json::put(&shell, member->key, nullptr);
    return with_raw_members(transfer::move(shell),
                            std::get<ir::JsonObjectMembers>(transfer::move(split)));
}
inline std::optional<State> decode(std::string raw) {
    auto split = ir::split_json_object_strict(raw);
    auto* members = std::get_if<ir::JsonObjectMembers>(&split);
    if (!members)
        return {};
    auto data = std::optional<Json>(Json::object());
    std::optional<std::string> source_json, provider_result_json;
    for (auto member = (*members).begin(); member != (*members).end(); ++member) {
        if (member->key == "source") {
            auto source = source_record(std::exchange(member->value, {}));
            if (!source)
                return {};
            wire_json::put(&*data, "source", std::exchange(source->policy, {}));
            source_json.emplace(std::exchange(source->raw, {}));
        } else if (member->key == "result") {
            auto split_result = ir::split_json_object_strict(member->value);
            auto* result_members = std::get_if<ir::JsonObjectMembers>(&split_result);
            if (!result_members)
                return {};
            Json result = Json::object();
            for (auto entry = (*result_members).begin(); entry != (*result_members).end();
                 ++entry) {
                if (entry->key == "provider_result") {
                    provider_result_json.emplace(std::exchange(entry->value, {}));
                    wire_json::put(&result, entry->key, nullptr);
                } else {
                    auto value = parsed(std::exchange(entry->value, {}));
                    if (!value)
                        return {};
                    wire_json::put(&result, entry->key, *transfer::move(value));
                }
            }
            wire_json::put(&*data, "result", transfer::move(result));
        } else {
            auto value = parsed(std::exchange(member->value, {}));
            if (!value)
                return {};
            wire_json::put(&(*data), member->key, *transfer::move(value));
        }
    }
    if (!source_json)
        return {};
    for (auto key : {"batch_id", "status", "provider_id", "authorization", "error"})
        if (!field(&*data, key, Json::value_t::string))
            return {};
    for (auto key : {"source", "route", "result"})
        if (!field(&*data, key, Json::value_t::object))
            return {};
    for (auto key : {"drafts", "diagnostics"})
        if (!field(&*data, key, Json::value_t::array))
            return {};
    auto rev = data->find("revision");
    if (rev == data->end() || !rev->is_number_integer() ||
        (!rev->is_number_unsigned() && rev->get<std::int64_t>() < 0))
        return {};
    auto state = phase(data->at("status").get<std::string>());
    if (!state)
        return {};
    std::set<std::string, std::less<>> seen;
    for (auto draft_it = (data->at("drafts")).begin(); draft_it != (data->at("drafts")).end();
         ++draft_it) {
        auto* draft = &*draft_it;
        if (!draft->is_object() || !field(draft, "candidate_id", Json::value_t::string) ||
            !field(draft, "decision", Json::value_t::string) ||
            !field(draft, "edited", Json::value_t::boolean) ||
            !field(draft, "content", Json::value_t::object))
            return {};
        if (!seen.insert(draft->at("candidate_id").get<std::string>()).second)
            return {};
        auto const* decision = &draft->at("decision");
        if (*decision != "pending" && *decision != "accepted" && *decision != "skipped")
            return {};
        auto const* content = &draft->at("content");
        for (auto key : {"kind", "title", "summary", "search_text", "source_excerpt"})
            if (!field(content, key, Json::value_t::string))
                return {};
        auto topics = content->find("topics");
        if (topics == content->end() || !strings(&*topics))
            return {};
        if (content->at("kind") == "case") {
            auto star = content->find("star");
            if (star == content->end() || !star->is_object())
                return {};
            for (auto key : proposal::star_fields)
                if (!field(&*star, key, Json::value_t::string))
                    return {};
        } else if (content->at("kind") != "fact")
            return {};
    }
    auto revision = rev->get<std::uint64_t>();
    return State{*transfer::move(data), *state, revision, *transfer::move(source_json),
                 transfer::move(provider_result_json)};
}
inline bool advance(State* state, std::uint64_t count) {
    if (state->revision > std::numeric_limits<std::uint64_t>::max() - count)
        return false;
    state->revision += count;
    wire_json::put(&state->value, "revision", state->revision);
    return true;
}
inline bool advance(State* state) {
    return advance(state, 1);
}

inline bool transition(State* state, E event) {
    auto next = target(state->phase, event);
    if (!next)
        return false;
    state->phase = *next;
    wire_json::put(&state->value, "status", spelling(*next));
    return true;
}
inline Reply output(State state, bool submit) {
    ir::JsonObjectMembers members;
    members.push_back({"source", std::exchange(state.source_json, {})});
    if (state.provider_result_json) {
        auto result =
            with_raw_member(std::exchange(state.value.at("result"), {}), "provider_result",
                            std::exchange(*state.provider_result_json, {}));
        members.push_back({"result", transfer::move(result)});
    }
    return {Code::ok,
            {},
            with_raw_members(transfer::move(state).value, transfer::move(members)),
            submit};
}
inline Reply output(State state) {
    return output(transfer::move(state), false);
}

inline Reply check_owner(OwnerCheck value) {
    if (!value.saved.present || !value.incoming.present ||
        value.saved.endpoint != value.incoming.endpoint)
        return refused("This review belongs to a different endpoint.");
    if (value.saved.chat != value.incoming.chat || value.saved.thread != value.incoming.thread ||
        (value.saved.user_bound && value.saved.user != value.incoming.user))
        return refused("This review belongs to a different user or conversation.");
    return {};
}
inline Reply select_pending(PendingQuery query) {
    for (std::size_t i = 0; i < query.candidates.size(); ++i) {
        auto candidate = std::exchange(query.candidates[i], {});
        if (!candidate.completed &&
            check_owner({transfer::move(candidate).owner, query.incoming}).code == Code::ok)
            return {Code::ok, {}, std::to_string(i)};
    }
    return refused("No pending memory proposals.");
}
// Only the normalized human Task identity crosses the language boundary.
// Accepted-draft selection, scope and mutation identity are owned here.
inline Reply requests_from_state(State state, std::string source_task) {
    auto const* source = &state.value.at("source");
    auto task = source->find("task_id");
    if (task == source->end() || !proposal::truthy(&*task)) {
        if (!source_task.empty())
            return malformed();
    } else if (source_task.empty() || (task->is_string() && *task != source_task))
        return malformed();
    if (auto kind = source->find("source_kind");
        kind != source->end() && *kind == "bunshin" && source_task.empty())
        return refused("Bunshin proposal has no authoritative Task binding.");
    std::string rows = "[";
    bool first = true;
    auto batch = state.value.at("batch_id").get<std::string>();
    for (auto draft_it = (state.value.at("drafts")).begin();
         draft_it != (state.value.at("drafts")).end(); ++draft_it) {
        auto* draft = &*draft_it;
        if (draft->at("decision") != "accepted")
            continue;
        auto const* content = &draft->at("content");
        Json task_id = nullptr, canonical = nullptr;
        if (!source_task.empty())
            wire_json::replace(&task_id, source_task);
        else if (auto item = content->find("task_id"); item != content->end() && !item->is_null()) {
            if (!item->is_string())
                return malformed();
            if (!item->get<std::string>().empty())
                wire_json::replace(&task_id, *item);
        }
        if (auto item = content->find("canonical_key"); item != content->end()) {
            if (!item->is_null() && !item->is_string())
                return malformed();
            wire_json::replace(&canonical, *item);
        }
        Json payload{{"memory_candidate_source", "approval"},
                     {"source", nullptr},
                     {"source_excerpt", content->at("source_excerpt")},
                     {"user_edited", draft->at("edited")}};
        Json row{{"kind", content->at("kind")},
                 {"mutation_id", batch + ":" + draft->at("candidate_id").get<std::string>()},
                 {"title", content->at("title")},
                 {"summary", content->at("summary")},
                 {"search_text", content->at("search_text")},
                 {"scope", task_id.is_null() ? "system" : "task"},
                 {"task_id", transfer::move(task_id)},
                 {"canonical_key", transfer::move(canonical)},
                 {"dedupe_fingerprint", nullptr},
                 {"topics", content->at("topics")}};
        auto star = content->find("star");
        if (star != content->end() && !star->is_null() && !(star->is_string() && *star == "")) {
            if (!star->is_object())
                return malformed();
            for (auto it = star->begin(); it != star->end(); ++it)
                if (std::ranges::find(proposal::star_fields, it.key()) ==
                        proposal::star_fields.end() ||
                    !it->is_string())
                    return malformed();
        }
        for (auto key : proposal::star_fields) {
            Json field = "";
            if (star != content->end() && star->is_object()) {
                if (auto value = star->find(key); value != star->end()) {
                    wire_json::replace(&field, *value);
                    wire_json::put(&payload, key, field);
                }
            }
            wire_json::put(&row, std::string(key) + "_text", transfer::move(field));
        }
        wire_json::put(&row, "payload", nullptr);
        if (!first)
            rows += ',';
        first = false;
        rows +=
            with_raw_member(transfer::move(row), "payload",
                            with_raw_member(transfer::move(payload), "source", state.source_json));
    }
    rows += ']';
    return {Code::ok, {}, transfer::move(rows)};
}
inline Reply requests(std::string raw, std::string source_task) {
    auto state = decode(transfer::move(raw));
    if (!state)
        return malformed();
    return requests_from_state(*transfer::move(state), transfer::move(source_task));
}
inline std::size_t line_break(std::string_view value) noexcept {
    if (value.empty())
        return 0;
    auto c = static_cast<unsigned char>(value.front());
    if (c == '\r')
        return value.starts_with("\r\n") ? 2 : 1;
    if (c == '\n' || c == '\v' || c == '\f' || (c >= 0x1c && c <= 0x1e))
        return 1;
    if (value.starts_with("\xc2\x85"))
        return 2;
    if (value.starts_with("\xe2\x80\xa8") || value.starts_with("\xe2\x80\xa9"))
        return 3;
    return 0;
}
inline Json topics(std::string value) {
    Json result = Json::array();
    std::set<std::string, std::less<>> seen;
    auto add = [seen = &seen, result = &result](std::string_view raw) {
        auto line = text::strip(std::string(raw));
        if (!line.empty() && seen->insert(line).second)
            result->push_back(transfer::move(line));
    };
    std::size_t start = 0, cursor = 0;
    std::string_view body = value;
    while (cursor < body.size()) {
        if (auto width = line_break(body.substr(cursor))) {
            add(body.substr(start, cursor - start));
            cursor += width;
            start = cursor;
        } else
            ++cursor;
    }
    add(body.substr(start));
    return result;
}
inline Reply create(std::string batch, std::string provider, std::string source_raw,
                    std::string route_raw, std::string candidates_raw, bool legacy) {
    auto source = source_record(transfer::move(source_raw));
    auto route = parsed(transfer::move(route_raw)),
         candidates = parsed(transfer::move(candidates_raw));
    if (!source || !route || !candidates || !route->is_object() || batch.empty() ||
        provider.empty())
        return malformed();
    auto normalized = proposal::normalize(
        *transfer::move(candidates),
        legacy ? std::nullopt : std::optional<std::size_t>(proposal::default_limit));
    Json diagnostics = std::exchange(normalized.diagnostics, {}), drafts = Json::array();
    if (auto found = source->policy.find("normalization_diagnostics");
        found != source->policy.end() && proposal::truthy(&*found)) {
        // Preserve the existing JSON iterable behavior at the stored source
        // boundary. Strings iterate Unicode scalars, objects iterate keys.
        if (found->is_array()) {
            for (auto item = (*found).cbegin(); item != (*found).cend(); ++item)
                diagnostics.push_back(*item);
        } else if (found->is_object()) {
            for (auto it = found->begin(); it != found->end(); ++it)
                diagnostics.push_back(it.key());
        } else if (found->is_string()) {
            auto body = found->get<std::string>();
            for (std::size_t at = 0; at < body.size();) {
                auto first = static_cast<unsigned char>(body[at]);
                std::size_t width = first < 0x80 ? 1 : first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
                diagnostics.push_back(body.substr(at, width));
                at += width;
            }
        } else
            return refused("invalid memory proposal normalization diagnostics");
    }
    std::size_t index = 0;
    for (auto item_it = (normalized.candidates).begin(); item_it != (normalized.candidates).end();
         ++item_it) {
        auto item = std::exchange(*item_it, {});
        auto search = item.find("search_text");
        if (search == item.end() || !proposal::truthy(&*search)) {
            auto excerpt = item.at("source_excerpt");
            wire_json::put(&item, "search_text", transfer::move(excerpt));
        }
        if (!item.contains("topics"))
            wire_json::put(&item, "topics", Json::array());
        drafts.push_back({{"candidate_id", "c" + std::to_string(++index)},
                          {"content", transfer::move(item)},
                          {"decision", "pending"},
                          {"edited", false}});
    }
    Json state{{"batch_id", transfer::move(batch)},
               {"revision", 1},
               {"status", drafts.empty() ? "completed" : "reviewing"},
               {"source", std::exchange(source->policy, {})},
               {"route", *transfer::move(route)},
               {"drafts", transfer::move(drafts)},
               {"diagnostics", transfer::move(diagnostics)},
               {"provider_id", transfer::move(provider)},
               {"authorization", ""},
               {"result", Json::object()},
               {"error", ""}};
    return {Code::ok,
            {},
            with_raw_member(transfer::move(state), "source", std::exchange(source->raw, {}))};
}
inline Reply resume(std::string raw, std::string route_raw) {
    auto state = decode(transfer::move(raw));
    auto route = parsed(transfer::move(route_raw));
    if (!state || !route || !route->is_object())
        return malformed();
    if (!advance(&*state))
        return refused("Memory review revision exhausted.");
    wire_json::put(&state->value, "route", *transfer::move(route));
    return output(*transfer::move(state));
}
inline bool submit_operation(std::string_view value) noexcept {
    return value == "submit" || value == "retry";
}
inline std::size_t count(State const* state, std::string_view decision) {
    std::size_t n = 0;
    auto const* drafts = &state->value.at("drafts");
    for (auto item = drafts->cbegin(); item != drafts->cend(); ++item)
        if (item->at("decision") == decision)
            ++n;
    return n;
}
inline Reply apply(std::string raw, Action action) {
    auto state = decode(transfer::move(raw));
    if (!state)
        return malformed();
    if (state->phase == S::Completed)
        return output(*transfer::move(state));
    if (action.revision != std::to_string(state->revision))
        return refused("This review has changed; reopen the current batch.");
    if (submit_operation(action.operation)) {
        if (count(&*state, "pending"))
            return refused("Mark every candidate before submitting the batch.");
        return output(*transfer::move(state), true);
    }
    if (action.operation == "accept" || action.operation == "skip" || action.operation == "save") {
        auto* drafts = &state->value.at("drafts");
        auto draft = drafts->begin();
        while (draft != drafts->end() && draft->at("candidate_id") != action.candidate)
            ++draft;
        if (draft == drafts->end())
            return refused("Candidate not found.");
        if (action.operation == "save") {
            auto* content = &draft->at("content");
            auto key = std::string_view(action.field);
            bool star =
                std::ranges::find(proposal::star_fields, key) != proposal::star_fields.end();
            if (key != "title" && key != "summary" && key != "search_text" && key != "topics" &&
                !(star && content->at("kind") == "case"))
                return refused("This field cannot be edited.");
            if (!action.value || (key != "topics" && text::strip(*action.value).empty()))
                return refused("Enter the complete field value.");
            if (star)
                wire_json::put(&content->at("star"), action.field,
                               std::exchange(*action.value, {}));
            else if (key == "topics")
                wire_json::put(&(*content), action.field, topics(std::exchange(*action.value, {})));
            else
                wire_json::put(&(*content), action.field, std::exchange(*action.value, {}));
            wire_json::put(&*draft, "edited", true);
            wire_json::put(&*draft, "decision", "pending");
        } else
            wire_json::put(&*draft, "decision",
                           action.operation == "accept" ? "accepted" : "skipped");
        if (!transition(&*state, E::Edit))
            return malformed();
        wire_json::put(&state->value, "authorization", "");
    } else if (action.operation != "view" && action.operation != "edit" &&
               action.operation != "field" && action.operation != "overview")
        return refused("Unknown review action.");
    if (!advance(&*state))
        return refused("Memory review revision exhausted.");
    return output(*transfer::move(state));
}
inline bool complete(State* state, E event, Json refs, std::optional<std::string> provider,
                     std::uint64_t increments) {
    if (!transition(state, event) || !advance(state, increments))
        return false;
    Json result{{"references", transfer::move(refs)},
                {"accepted", count(state, "accepted")},
                {"skipped", count(state, "skipped")}};
    if (provider)
        wire_json::put(&result, "provider_result", nullptr);
    if (provider)
        state->provider_result_json.emplace(*transfer::move(provider));
    else
        state->provider_result_json.reset();
    wire_json::put(&state->value, "result", transfer::move(result));
    wire_json::put(&state->value, "drafts", Json::array());
    wire_json::put(&state->value, "authorization", "");
    wire_json::put(&state->value, "error", "");
    return true;
}
inline bool digest_string(std::string_view value) noexcept {
    return value.size() == 64 && std::ranges::all_of(value, [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}
inline Reply submit(std::string raw, Action action, unsigned requests, std::string digest) {
    auto state = decode(transfer::move(raw));
    if (!state)
        return malformed();
    if (state->phase == S::Completed || !submit_operation(action.operation) ||
        action.revision != std::to_string(state->revision))
        return refused("This review has changed; reopen the current batch.");
    if (count(&*state, "pending"))
        return refused("Mark every candidate before submitting the batch.");
    if (requests != count(&*state, "accepted") || (requests && !digest_string(digest)))
        return malformed();
    if (!requests) {
        if (!complete(&*state, E::CompleteEmpty, Json::array(), {}, 2))
            return refused("Memory review revision exhausted.");
    } else {
        if (!transition(&*state, E::Authorize) || !advance(&*state))
            return refused("Memory review revision exhausted.");
        wire_json::put(&state->value, "authorization", transfer::move(digest));
    }
    return output(*transfer::move(state));
}
inline Reply check_submission(std::string raw, std::string digest) {
    auto state = decode(transfer::move(raw));
    if (!state)
        return malformed();
    if (state->phase != S::Authorized || !digest_string(digest) ||
        state->value.at("authorization") != digest)
        return refused("This batch has not received final submission authorization.");
    return {};
}
inline Reply should_reconcile(std::string raw) {
    auto state = decode(transfer::move(raw));
    if (!state)
        return malformed();
    return {Code::ok,
            {},
            state->phase != S::Completed && state->value.at("authorization") != "" ? "true"
                                                                                   : "false"};
}
inline Reply matches_provider(std::string raw, std::string provider, bool available) {
    auto state = decode(transfer::move(raw));
    if (!state)
        return malformed();
    return {
        Code::ok, {}, available && state->value.at("provider_id") == provider ? "true" : "false"};
}
inline Reply finish(std::string raw, std::string refs_raw, std::string provider_raw) {
    auto state = decode(transfer::move(raw));
    auto refs = parsed(transfer::move(refs_raw));
    auto provider = opaque_object(provider_raw);
    if (!provider) {
        auto absent = parsed(transfer::move(provider_raw));
        if (!absent || !absent->is_null())
            return malformed();
    }
    if (!state || !refs || !strings(&*refs) ||
        !digest_string(state->value.at("authorization").get<std::string>()))
        return malformed();
    if (!complete(&*state, E::CompleteReceipt, *transfer::move(refs), transfer::move(provider), 1))
        return malformed();
    return output(*transfer::move(state));
}
inline Reply reconcile(std::string raw, std::string digest, std::string receipt_digest,
                       std::string refs) {
    if (!digest_string(digest) || digest != receipt_digest)
        return refused("The batch commit receipt does not match the draft.");
    // A receipt can settle an authorized or failed batch; never replay the provider.
    return finish(transfer::move(raw), transfer::move(refs), "null");
}
inline Reply fail(std::string raw, std::string diagnostic, std::string provider_raw) {
    auto state = decode(transfer::move(raw));
    auto provider = opaque_object(transfer::move(provider_raw));
    if (!state || !provider ||
        !digest_string(state->value.at("authorization").get<std::string>()) ||
        !transition(&*state, E::Fail) || !advance(&*state))
        return malformed();
    wire_json::put(&state->value, "error", transfer::move(diagnostic));
    wire_json::put(&state->value.at("result"), "provider_result", nullptr);
    state->provider_result_json.emplace(*transfer::move(provider));
    return output(*transfer::move(state));
}
// Explicit forgetting is independent of approval/submission. It scrubs an
// existing review in the same catalogue transaction as its tombstone.
inline Reply invalidate(std::string raw) {
    auto state = decode(transfer::move(raw));
    if (!state || !transition(&*state, E::Invalidate) || !advance(&*state))
        return malformed();
    state->source_json.assign("{}");
    state->provider_result_json.reset();
    wire_json::put(&state->value, "source", Json::object());
    wire_json::put(&state->value, "drafts", Json::array());
    wire_json::put(&state->value, "authorization", "");
    wire_json::put(&state->value, "result", {{"invalidated", true}});
    wire_json::put(&state->value, "error", "");
    return output(*transfer::move(state));
}

}
