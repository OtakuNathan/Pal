#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "review_store_lane.hpp"
#include "review_request_batch.hpp"
#include "review_facet.hpp"

namespace pal::native_v1::memory::review_coordinator {
namespace r = review;
namespace s = review_state;
using Json = ir::Json;
enum class Kind : unsigned { stage, get, apply, commit };
struct Command {
    Kind kind;
    std::string batch, provider, source, route, candidates, timestamp, correlation;
    bool flag = false; // stage: legacy; get: resume
    s::Action action{};
};
struct Receipt {
    s::Reply domain{};
    r::Status storage{};
    r::Status cleanup{};
    [[nodiscard]] bool ok() const noexcept {
        return domain.code == s::Code::ok && storage.ok() && cleanup.ok();
    }
    std::string result{}; // explicit commit result status, separate from durable state
};
inline Receipt semantic(s::Reply value) {
    return {transfer::move(value)};
}
inline Receipt storage(r::Status value) {
    return {{}, value};
}
inline Receipt refuse(std::string reason) {
    return semantic(s::refused(transfer::move(reason)));
}
inline Receipt malformed() {
    return semantic(s::malformed());
}
inline std::optional<std::string> string_fact(Json const value) {
    if (!proposal::truthy(&value))
        return std::string{};
    if (value.is_string())
        return value.get<std::string>();
    return persistence::legacy_display::display(value.dump());
}
inline std::optional<s::OwnerIdentity> owner_identity(Json value) {
    if (value.is_null())
        return s::OwnerIdentity{false, {}, {}, {}, {}, false};
    if (!value.is_object() || !s::field(&value, "endpoint_id", Json::value_t::string))
        return {};
    auto endpoint = value.at("endpoint_id").get<std::string>();
    Json target = value.value("reply_target", Json::object());
    if (!proposal::truthy(&target))
        wire_json::replace(&target, Json::object());
    if (!target.is_object())
        return {};
    auto chat = string_fact(target.value("chat_id", Json(nullptr))),
         thread = string_fact(target.value("thread_id", Json(nullptr))),
         user = string_fact(target.value("user_id", Json(nullptr)));
    if (!chat || !thread || !user)
        return {};
    return s::OwnerIdentity{true,
                            transfer::move(endpoint),
                            *transfer::move(chat),
                            *transfer::move(thread),
                            *transfer::move(user),
                            target.contains("user_id") && proposal::truthy(&target.at("user_id"))};
}
inline std::optional<std::string> hash(std::string raw) {
    auto canonical = persistence::legacy_display::canonical_json(raw);
    if (!canonical)
        return {};
    auto digest = persistence::sha256_text(*canonical);
    if (!digest.failure.ok())
        return {};
    return persistence::hex(digest.value);
}
inline s::BatchReply batch(std::string raw) {
    auto state = s::decode(raw);
    if (!state)
        return {s::Code::malformed, "invalid durable memory review state"};
    auto task = string_fact(state->value.at("source").value("task_id", Json(nullptr)));
    if (!task)
        return {s::Code::malformed, "invalid durable task identity"};
    return s::request_batch(transfer::move(raw), *transfer::move(task));
}
inline r::Status checked(r::Reply const reply, std::uint64_t ticket, r::Extent extent) {
    if (!reply.status.ok())
        return reply.status;
    if (reply.ticket != ticket || !reply.rows.empty() || reply.status.extent != extent)
        return {r::Code::invalid};
    return {};
}
// One synchronous owner-local operation. I/O remains on the existing FF
// lane. No foreign callback runs under a SQLite mutation transaction
// except the existing receipt lookup (which refuses a busy generation).
template <class StorePort, class Facet> class Operation {
    Facet facet_;
    std::uint64_t operation_, sequence_ = 0, ticket_ = 0;

  public:
    Operation(std::uint64_t operation, Facet facet)
        : facet_(transfer::move(facet)), operation_(operation) {}
    r::Status begin(StorePort* lane) {
        auto reply = lane->apply(r::Begin{operation_, ++sequence_});
        if (!reply.status.ok() || !reply.ticket || !reply.rows.empty() ||
            reply.status.extent != r::Extent::not_applied)
            return reply.status.ok() ? r::Status{r::Code::invalid} : reply.status;
        ticket_ = reply.ticket;
        return {};
    }
    r::Reply read(StorePort* lane, std::string batch) {
        auto reply = lane->apply(r::Read{ticket_, batch});
        if (reply.status.code == r::Code::missing && reply.ticket == ticket_ &&
            reply.rows.empty() && reply.status.extent == r::Extent::not_applied)
            return {{}, ticket_};
        if (reply.status.ok() &&
            (reply.ticket != ticket_ || reply.status.extent != r::Extent::not_applied ||
             reply.rows.size() != 1 || reply.rows.front().batch != batch))
            return {{r::Code::invalid}};
        return reply;
    }
    r::Reply list(StorePort* lane) {
        auto reply = lane->apply(r::List{ticket_});
        if (reply.status.ok() &&
            (reply.ticket != ticket_ || reply.status.extent != r::Extent::not_applied))
            return {{r::Code::invalid}};
        return reply;
    }
    r::Status insert(StorePort* lane, r::Row row) {
        return checked(lane->apply(r::Insert{ticket_, transfer::move(row)}), ticket_,
                       r::Extent::not_applied);
    }
    r::Status save(StorePort* lane, std::string batch, std::string raw, std::string timestamp) {
        return checked(lane->apply(r::Save{ticket_, transfer::move(batch), transfer::move(raw),
                                           transfer::move(timestamp)}),
                       ticket_, r::Extent::not_applied);
    }
    r::Status finish(StorePort* lane, bool commit) {
        if (!ticket_)
            return {};
        auto ticket = ticket_;
        auto result = checked(lane->apply(r::Finish{ticket, commit}), ticket,
                              commit ? r::Extent::committed : r::Extent::rolled_back);
        if (result.ok())
            ticket_ = 0;
        return result;
    }
    r::Status leave(StorePort* lane) {
        // Only reconcile this precise transaction after failure. Never replay
        // any provider or review action in response to an uncertain receipt.
        auto seen = lane->apply(r::Inspect{operation_, sequence_});
        if (!seen.status.ok())
            return seen.status;
        if (seen.ticket) {
            auto result = checked(lane->apply(r::Finish{seen.ticket, false}), seen.ticket,
                                  r::Extent::rolled_back);
            if (!result.ok())
                return result;
        }
        return checked(lane->apply(r::Leave{operation_}), operation_, r::Extent::not_applied);
    }

  private:
    Receipt reconcile(s::State state, std::string raw) {
        if (state.phase == s::S::Completed || state.value.at("authorization") == "")
            return semantic({s::Code::ok, {}, transfer::move(raw)});
        auto reply = facet_(FacetRequest{FacetKind::receipt,
                                         state.value.at("provider_id").get<std::string>(),
                                         state.value.at("batch_id").get<std::string>()});
        if (reply.code == FacetCode::absent)
            return semantic({s::Code::ok, {}, transfer::move(raw)});
        if (reply.code != FacetCode::ok)
            return semantic(
                {reply.code == FacetCode::unavailable ? s::Code::malformed : s::Code::refused,
                 std::exchange(reply.diagnostic, {})});
        auto requests = batch(raw);
        if (requests.code != s::Code::ok)
            return semantic({requests.code, std::exchange(requests.diagnostic, {})});
        return semantic(s::reconcile(transfer::move(raw), transfer::move(requests).digest,
                                     std::exchange(reply.digest, {}),
                                     std::exchange(reply.refs, {})));
    }

  public:
    Receipt work(StorePort* lane, Command input) {
        if (auto status = begin(lane); !status.ok())
            return storage(status);
        if (input.kind == Kind::stage) {
            auto route = s::parsed(input.route);
            if (!route || route->is_null())
                return refuse("Memory proposal has no delivery route.");
            auto incoming = owner_identity(*route);
            auto identity = hash(Json(input.batch).dump());
            auto digest =
                hash("{\"candidates\":" + input.candidates + ",\"source\":" + input.source + "}");
            if (!incoming || !identity || !digest)
                return malformed();
            auto batch_id = "mr_" + identity->substr(0, 20);
            auto rows = read(lane, batch_id);
            if (!rows.status.ok())
                return storage(rows.status);
            if (rows.rows.size() > 1)
                return malformed();
            if (!rows.rows.empty()) {
                auto* row = &rows.rows.front();
                auto saved = s::decode(row->state);
                if (!saved)
                    return malformed();
                auto owner = owner_identity(saved->value.at("route"));
                if (!owner)
                    return malformed();
                auto admitted = s::check_owner({*transfer::move(owner), *transfer::move(incoming)});
                if (admitted.code != s::Code::ok)
                    return semantic(transfer::move(admitted));
                if (row->source_hash != *digest)
                    return refuse(
                        "Proposal content changed under the same ID; use a new proposal version.");
                return semantic({s::Code::ok, {}, std::exchange(row->state, {})});
            }
            auto prepared = s::create(
                batch_id, std::exchange(input.provider, {}), std::exchange(input.source, {}),
                std::exchange(input.route, {}), std::exchange(input.candidates, {}), input.flag);
            if (prepared.code != s::Code::ok)
                return semantic(transfer::move(prepared));
            auto status = insert(lane, {transfer::move(batch_id), *transfer::move(digest),
                                        prepared.state, std::exchange(input.timestamp, {})});
            if (!status.ok())
                return storage(status);
            return semantic(transfer::move(prepared));
        }
        std::optional<s::OwnerIdentity> incoming;
        if (input.kind != Kind::commit) {
            auto route = s::parsed(input.route);
            if (!route)
                return malformed();
            auto identity = owner_identity(*transfer::move(route));
            if (!identity)
                return malformed();
            incoming.emplace(*transfer::move(identity));
        }
        auto rows =
            input.kind == Kind::get && input.batch.empty() ? list(lane) : read(lane, input.batch);
        if (!rows.status.ok())
            return storage(rows.status);
        std::string chosen;
        for (auto row : transfer::Drain{transfer::move(rows).rows}) {
            auto saved = s::decode(row.state);
            if (!saved || saved->value.at("batch_id") != row.batch)
                return malformed();
            if (incoming) {
                auto owner = owner_identity(saved->value.at("route"));
                if (!owner)
                    return malformed();
                auto admitted = s::check_owner({*transfer::move(owner), *incoming});
                if (input.batch.empty()) {
                    if (saved->phase == s::S::Completed || admitted.code != s::Code::ok)
                        continue;
                } else if (admitted.code != s::Code::ok)
                    return semantic(transfer::move(admitted));
            }
            chosen.assign(transfer::move(row).state);
            break;
        }
        if (chosen.empty())
            return refuse(input.batch.empty() && input.kind == Kind::get
                              ? "No pending memory proposals."
                              : "Memory review batch not found.");
        auto before = s::decode(chosen);
        if (!before)
            return malformed();
        auto current = reconcile(*transfer::move(before), transfer::move(chosen));
        if (!current.ok())
            return current;
        auto raw = transfer::move(current).domain.state;
        auto state = s::decode(raw);
        if (!state)
            return malformed();
        auto batch_id = state->value.at("batch_id").template get<std::string>();
        if (input.kind == Kind::get && input.flag) {
            auto result = s::resume(std::exchange(raw, {}), std::exchange(input.route, {}));
            if (result.code != s::Code::ok)
                return semantic(transfer::move(result));
            raw.assign(transfer::move(result).state);
        } else if (input.kind == Kind::apply) {
            auto result = s::apply(std::exchange(raw, {}), input.action);
            if (result.code != s::Code::ok)
                return semantic(transfer::move(result));
            raw.assign(std::exchange(result.state, {}));
            if (result.submit) {
                auto requests = batch(raw);
                if (requests.code != s::Code::ok)
                    return semantic({requests.code, std::exchange(requests.diagnostic, {})});
                auto decoded = s::decode(raw);
                if (!decoded)
                    return malformed();
                auto items = s::count(&*decoded, "accepted");
                if (items > std::numeric_limits<unsigned>::max())
                    return malformed();
                auto submitted = s::submit(std::exchange(raw, {}), std::exchange(input.action, {}),
                                           static_cast<unsigned>(items),
                                           !items ? "" : transfer::move(requests).digest);
                if (submitted.code != s::Code::ok)
                    return semantic(transfer::move(submitted));
                raw.assign(transfer::move(submitted).state);
            }
        } else if (input.kind == Kind::commit && state->phase != s::S::Completed) {
            auto requests = batch(raw);
            if (requests.code != s::Code::ok)
                return semantic({requests.code, std::exchange(requests.diagnostic, {})});
            auto authorized = s::check_submission(raw, requests.digest);
            if (authorized.code != s::Code::ok)
                return semantic(transfer::move(authorized));
            if (auto status = finish(lane, true); !status.ok())
                return storage(status);
            auto provider = state->value.at("provider_id").template get<std::string>();
            if (requests.requires_source_validation) {
                auto verified = facet_(FacetRequest{FacetKind::validate_source, provider, batch_id,
                                                    state->source_json});
                if (verified.code != FacetCode::ok)
                    return refuse(
                        "The proposal source is invalid or cannot currently be verified; nothing was submitted.");
            }
            auto result = facet_(FacetRequest{FacetKind::commit,
                                              transfer::move(provider),
                                              batch_id,
                                              {},
                                              std::exchange(requests.requests, {}),
                                              std::exchange(requests.source_refs, {})});
            if (result.code != FacetCode::ok)
                return semantic(
                    {result.code == FacetCode::unavailable ? s::Code::malformed : s::Code::refused,
                     std::exchange(result.diagnostic, {})});
            if (auto status = begin(lane); !status.ok())
                return storage(status);
            auto settled = result.status == "ok"
                               ? s::finish(transfer::move(raw), std::exchange(result.refs, {}),
                                           std::exchange(result.result, {}))
                               : s::fail(transfer::move(raw), std::exchange(result.diagnostic, {}),
                                         std::exchange(result.result, {}));
            if (settled.code != s::Code::ok)
                return semantic(transfer::move(settled));
            auto status = save(lane, transfer::move(batch_id), settled.state,
                               std::exchange(input.timestamp, {}));
            if (!status.ok())
                return storage(status);
            return {transfer::move(settled), {}, {}, std::exchange(result.status, {})};
        }
        auto status = save(lane, transfer::move(batch_id), raw, std::exchange(input.timestamp, {}));
        if (!status.ok())
            return storage(status);
        return {s::Reply{s::Code::ok, {}, transfer::move(raw)},
                {},
                {},
                input.kind == Kind::commit ? "ok" : ""};
    }
};
template <class StorePort, class Facet> Receipt run(StorePort* lane, Command input, Facet facet) {
    auto entered = lane->apply(r::Enter{input.correlation});
    if (!entered.status.ok() || !entered.ticket || !entered.rows.empty())
        return storage(entered.status.ok() ? r::Status{r::Code::invalid} : entered.status);
    Operation<StorePort, Facet> operation(entered.ticket, transfer::move(facet));
    auto result = operation.work(lane, transfer::move(input));
    auto settled = operation.finish(lane, result.ok());
    auto left = operation.leave(lane);
    auto cleanup =
        !settled.ok() ? settled : (!result.cleanup.ok() || left.ok() ? result.cleanup : left);
    return {std::exchange(result.domain, {}), result.storage, cleanup,
            transfer::move(result).result};
}
}
