#pragma once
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
    std::string result{}; // explicit commit result status, separate from durable state
};
inline Receipt semantic(s::Reply value) {
    return {std::move(value)};
}
inline Receipt storage(r::Status value) {
    return {{}, value};
}
inline Receipt refuse(std::string reason) {
    return semantic(s::refused(std::move(reason)));
}
inline Receipt malformed() {
    return semantic(s::malformed());
}
inline bool ok(Receipt const& value) {
    return value.domain.code == s::Code::ok && value.storage.ok() && value.cleanup.ok();
}
inline std::optional<std::string> string_fact(Json const& value) {
    if (!proposal::truthy(value))
        return std::string{};
    if (value.is_string())
        return value.get<std::string>();
    return persistence::legacy_display::display(value.dump());
}
inline std::optional<s::OwnerIdentity> owner_identity(Json value) {
    if (value.is_null())
        return s::OwnerIdentity{false, {}, {}, {}, {}, false};
    if (!value.is_object() || !s::field(value, "endpoint_id", Json::value_t::string))
        return {};
    auto endpoint = value.at("endpoint_id").get<std::string>();
    Json target = value.value("reply_target", Json::object());
    if (!proposal::truthy(target))
        target = Json::object();
    if (!target.is_object())
        return {};
    auto chat = string_fact(target.value("chat_id", Json(nullptr))),
         thread = string_fact(target.value("thread_id", Json(nullptr))),
         user = string_fact(target.value("user_id", Json(nullptr)));
    if (!chat || !thread || !user)
        return {};
    return s::OwnerIdentity{true,
                            std::move(endpoint),
                            std::move(*chat),
                            std::move(*thread),
                            std::move(*user),
                            proposal::truthy(target.value("user_id", Json(nullptr)))};
}
inline std::optional<std::string> hash(std::string raw) {
    auto canonical = persistence::legacy_display::canonical_json(raw);
    if (!canonical)
        return {};
    auto digest = persistence::sha256(
        {reinterpret_cast<unsigned char const*>(canonical->data()), canonical->size()});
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
    return s::request_batch(std::move(raw), std::move(*task));
}
inline r::Status checked(r::Reply const& reply, std::uint64_t ticket,
                         r::Extent extent = r::Extent::not_applied) {
    if (!reply.status.ok())
        return reply.status;
    if (reply.ticket != ticket || !reply.rows.empty() || reply.status.extent != extent)
        return {r::Code::invalid};
    return {};
}
// One synchronous owner-local operation. I/O remains on the existing FF
// lane. No foreign callback runs under a SQLite mutation transaction
// except the existing receipt lookup (which refuses a busy generation).
template <class StorePort> class Operation {
    StorePort* lane_; // scoped implementation borrow; never escapes this call
    std::uint64_t operation_, sequence_ = 0, ticket_ = 0;

  public:
    Operation(StorePort& lane, std::uint64_t operation) : lane_(&lane), operation_(operation) {}
    r::Status begin() {
        auto reply = lane_->apply(r::Begin{operation_, ++sequence_});
        if (!reply.status.ok() || !reply.ticket || !reply.rows.empty() ||
            reply.status.extent != r::Extent::not_applied)
            return reply.status.ok() ? r::Status{r::Code::invalid} : reply.status;
        ticket_ = reply.ticket;
        return {};
    }
    r::Reply read(std::string batch) {
        auto reply = lane_->apply(r::Read{ticket_, batch});
        if (reply.status.code == r::Code::missing && reply.ticket == ticket_ &&
            reply.rows.empty() && reply.status.extent == r::Extent::not_applied)
            return {{}, ticket_};
        if (reply.status.ok() &&
            (reply.ticket != ticket_ || reply.status.extent != r::Extent::not_applied ||
             reply.rows.size() != 1 || reply.rows.front().batch != batch))
            return {{r::Code::invalid}};
        return reply;
    }
    r::Reply list() {
        auto reply = lane_->apply(r::List{ticket_});
        if (reply.status.ok() &&
            (reply.ticket != ticket_ || reply.status.extent != r::Extent::not_applied))
            return {{r::Code::invalid}};
        return reply;
    }
    r::Status insert(r::Row row) {
        return checked(lane_->apply(r::Insert{ticket_, std::move(row)}), ticket_);
    }
    r::Status save(std::string batch, std::string raw, std::string timestamp) {
        return checked(
            lane_->apply(r::Save{ticket_, std::move(batch), std::move(raw), std::move(timestamp)}),
            ticket_);
    }
    r::Status finish(bool commit) {
        if (!ticket_)
            return {};
        auto ticket = ticket_;
        auto result = checked(lane_->apply(r::Finish{ticket, commit}), ticket,
                              commit ? r::Extent::committed : r::Extent::rolled_back);
        if (result.ok())
            ticket_ = 0;
        return result;
    }
    r::Status leave() {
        // Only reconcile this precise transaction after failure. Never replay
        // any provider or review action in response to an uncertain receipt.
        auto seen = lane_->apply(r::Inspect{operation_, sequence_});
        if (!seen.status.ok())
            return seen.status;
        if (seen.ticket) {
            auto result = checked(lane_->apply(r::Finish{seen.ticket, false}), seen.ticket,
                                  r::Extent::rolled_back);
            if (!result.ok())
                return result;
        }
        return checked(lane_->apply(r::Leave{operation_}), operation_);
    }
};
template <class Facet> Receipt reconcile(s::State state, std::string raw, Facet& facet) {
    if (state.phase == s::S::Completed || state.value.at("authorization") == "")
        return semantic({s::Code::ok, {}, std::move(raw)});
    auto reply =
        facet(FacetRequest{FacetKind::receipt, state.value.at("provider_id").get<std::string>(),
                           state.value.at("batch_id").get<std::string>()});
    if (reply.code == FacetCode::absent)
        return semantic({s::Code::ok, {}, std::move(raw)});
    if (reply.code != FacetCode::ok)
        return semantic(
            {reply.code == FacetCode::unavailable ? s::Code::malformed : s::Code::refused,
             std::move(reply.diagnostic)});
    auto requests = batch(raw);
    if (requests.code != s::Code::ok)
        return semantic({requests.code, std::move(requests.diagnostic)});
    return semantic(s::reconcile(std::move(raw), std::move(requests.digest),
                                 std::move(reply.digest), std::move(reply.refs)));
}
template <class StorePort, class Facet>
Receipt work(Operation<StorePort>& op, Command input, Facet& facet) {
    if (auto status = op.begin(); !status.ok())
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
        auto rows = op.read(batch_id);
        if (!rows.status.ok())
            return storage(rows.status);
        if (rows.rows.size() > 1)
            return malformed();
        if (!rows.rows.empty()) {
            auto row = std::move(rows.rows.front());
            auto saved = s::decode(row.state);
            if (!saved)
                return malformed();
            auto owner = owner_identity(saved->value.at("route"));
            if (!owner)
                return malformed();
            auto admitted = s::check_owner({std::move(*owner), std::move(*incoming)});
            if (admitted.code != s::Code::ok)
                return semantic(std::move(admitted));
            if (row.source_hash != *digest)
                return refuse(
                    "Proposal content changed under the same ID; use a new proposal version.");
            return semantic({s::Code::ok, {}, std::move(row.state)});
        }
        auto prepared = s::create(batch_id, std::move(input.provider), std::move(input.source),
                                  std::move(input.route), std::move(input.candidates), input.flag);
        if (prepared.code != s::Code::ok)
            return semantic(std::move(prepared));
        auto status = op.insert(
            {std::move(batch_id), std::move(*digest), prepared.state, std::move(input.timestamp)});
        if (!status.ok())
            return storage(status);
        return semantic(std::move(prepared));
    }
    std::optional<s::OwnerIdentity> incoming;
    if (input.kind != Kind::commit) {
        auto route = s::parsed(input.route);
        if (!route)
            return malformed();
        incoming = owner_identity(std::move(*route));
        if (!incoming)
            return malformed();
    }
    auto rows = input.kind == Kind::get && input.batch.empty() ? op.list() : op.read(input.batch);
    if (!rows.status.ok())
        return storage(rows.status);
    std::string raw;
    for (auto& row : rows.rows) {
        auto saved = s::decode(row.state);
        if (!saved || saved->value.at("batch_id") != row.batch)
            return malformed();
        if (incoming) {
            auto owner = owner_identity(saved->value.at("route"));
            if (!owner)
                return malformed();
            auto admitted = s::check_owner({std::move(*owner), *incoming});
            if (input.batch.empty()) {
                if (saved->phase == s::S::Completed || admitted.code != s::Code::ok)
                    continue;
            } else if (admitted.code != s::Code::ok)
                return semantic(std::move(admitted));
        }
        raw = std::move(row.state);
        break;
    }
    if (raw.empty())
        return refuse(input.batch.empty() && input.kind == Kind::get
                          ? "No pending memory proposals."
                          : "Memory review batch not found.");
    auto state = s::decode(raw);
    if (!state)
        return malformed();
    auto current = reconcile(std::move(*state), std::move(raw), facet);
    if (!ok(current))
        return current;
    raw = std::move(current.domain.state);
    state = s::decode(raw);
    if (!state)
        return malformed();
    auto batch_id = state->value.at("batch_id").get<std::string>();
    if (input.kind == Kind::get && input.flag) {
        auto result = s::resume(std::move(raw), std::move(input.route));
        if (result.code != s::Code::ok)
            return semantic(std::move(result));
        raw = std::move(result.state);
    } else if (input.kind == Kind::apply) {
        auto result = s::apply(std::move(raw), input.action);
        if (result.code != s::Code::ok)
            return semantic(std::move(result));
        raw = std::move(result.state);
        if (result.submit) {
            auto requests = batch(raw);
            if (requests.code != s::Code::ok)
                return semantic({requests.code, std::move(requests.diagnostic)});
            auto decoded = s::decode(raw);
            if (!decoded)
                return malformed();
            auto items = s::count(*decoded, "accepted");
            if (items > std::numeric_limits<unsigned>::max())
                return malformed();
            auto submitted =
                s::submit(std::move(raw), std::move(input.action), static_cast<unsigned>(items),
                          !items ? "" : std::move(requests.digest));
            if (submitted.code != s::Code::ok)
                return semantic(std::move(submitted));
            raw = std::move(submitted.state);
        }
    } else if (input.kind == Kind::commit && state->phase != s::S::Completed) {
        auto requests = batch(raw);
        if (requests.code != s::Code::ok)
            return semantic({requests.code, std::move(requests.diagnostic)});
        auto authorized = s::check_submission(raw, requests.digest);
        if (authorized.code != s::Code::ok)
            return semantic(std::move(authorized));
        if (auto status = op.finish(true); !status.ok())
            return storage(status);
        auto provider = state->value.at("provider_id").get<std::string>();
        if (requests.requires_source_validation) {
            auto verified = facet(
                FacetRequest{FacetKind::validate_source, provider, batch_id, state->source_json});
            if (verified.code != FacetCode::ok)
                return refuse(
                    "The proposal source is invalid or cannot currently be verified; nothing was submitted.");
        }
        auto result = facet(FacetRequest{FacetKind::commit,
                                         std::move(provider),
                                         batch_id,
                                         {},
                                         std::move(requests.requests),
                                         std::move(requests.source_refs)});
        if (result.code != FacetCode::ok)
            return semantic(
                {result.code == FacetCode::unavailable ? s::Code::malformed : s::Code::refused,
                 std::move(result.diagnostic)});
        if (auto status = op.begin(); !status.ok())
            return storage(status);
        auto settled =
            result.status == "ok"
                ? s::finish(std::move(raw), std::move(result.refs), std::move(result.result))
                : s::fail(std::move(raw), std::move(result.diagnostic), std::move(result.result));
        if (settled.code != s::Code::ok)
            return semantic(std::move(settled));
        auto status = op.save(std::move(batch_id), settled.state, std::move(input.timestamp));
        if (!status.ok())
            return storage(status);
        return {std::move(settled), {}, {}, std::move(result.status)};
    }
    auto status = op.save(std::move(batch_id), raw, std::move(input.timestamp));
    if (!status.ok())
        return storage(status);
    return {
        s::Reply{s::Code::ok, {}, std::move(raw)}, {}, {}, input.kind == Kind::commit ? "ok" : ""};
}
template <class StorePort, class Facet> Receipt run(StorePort& lane, Command input, Facet facet) {
    auto entered = lane.apply(r::Enter{input.correlation});
    if (!entered.status.ok() || !entered.ticket || !entered.rows.empty())
        return storage(entered.status.ok() ? r::Status{r::Code::invalid} : entered.status);
    Operation operation(lane, entered.ticket);
    auto result = work(operation, std::move(input), facet);
    auto settled = operation.finish(ok(result));
    if (!settled.ok())
        result.cleanup = settled;
    auto left = operation.leave();
    if (!left.ok() && result.cleanup.ok())
        result.cleanup = left;
    return result;
}
}
