#pragma once
#include "../../../include/pal_native/storage/owner.hpp"
#include "../../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../../include/pal_native/transfer.hpp"
#include "access_policy.hpp"
#include "../../../security/secret_port.hpp"
#include "../../shapes/json_exchange.hpp"
#include "pal_native/static_flow.hpp"
#include <portal/extensions/flux_foundry/async.h>
#define SM_DEF "subscription_access_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::subscription {
using Secret = security::SecretReply;
using SecretIo = security::SecretIo;
using SecretNumber = security::SecretNumber;
enum class AccessIntent { authorize, pause, resume };
struct AccessChanged {
    bool changed = false;
};
using AccessReply = std::variant<AccessAuthorization, AccessChanged, Failure>;
struct AccessMachine final : jacquard::SubscriptionAccessPhase::Machine<AccessMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(AccessMachine::validate_rulebook());
inline double access_now() noexcept {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}
inline std::string safe_field(std::string field) {
    if (field.size() > 160)
        return {};
    for (char c : field)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.' || c == ':' || c == '[' || c == ']'))
            return {};
    return field;
}
inline std::string json_field(ir::Json const* object, std::string_view key) {
    if (!object->is_object())
        return {};
    auto found = object->find(key);
    return found != object->end() && found->is_string() ? safe_field(found->get<std::string>())
                                                        : std::string{};
}
inline AccessFailureEvidence classify_provider(ir::Json const* raw, std::optional<unsigned> status,
                                               std::string request) {
    AccessFailureEvidence evidence{
        std::string(profile), "request_failed", {}, safe_field(transfer::move(request)), status};
    auto const* body = raw;
    if (raw->is_object()) {
        if (auto type = raw->find("type"); type != raw->end() && *type == "response.incomplete") {
            evidence.code.assign("response_incomplete");
            return evidence;
        }
        if (auto nested = raw->find("response"); nested != raw->end() && nested->is_object())
            body = std::addressof(*nested);
    }
    if (body->is_object()) {
        auto const* detail = body;
        if (auto error = body->find("error"); error != body->end()) {
            if (error->is_object())
                detail = std::addressof(*error);
            else if (error->is_string()) {
                auto code = safe_field(error->get<std::string>());
                if (!code.empty())
                    evidence.code.assign(transfer::move(code));
            }
        }
        auto code = json_field(detail, "code");
        if (!code.empty())
            evidence.code.assign(transfer::move(code));
        evidence.parameter.assign(json_field(detail, "param"));
        if (evidence.request_id.empty())
            evidence.request_id.assign(json_field(body, "request_id"));
    }
    return evidence;
}
inline bool retryable(AccessFailureEvidence evidence) {
    return evidence.code == "network_error" ||
           evidence.code == "subscription_sharing_usage_unavailable" ||
           evidence.code == "subscription_sharing_user_unavailable" ||
           (evidence.status && *evidence.status >= 500);
}
inline Failure access_failure(std::string code, FailureKind kind, std::string diagnostic) {
    auto value = shapes::failure(kind, Extent::not_submitted, transfer::move(diagnostic));
    value.access.emplace(AccessFailureEvidence{std::string(profile), transfer::move(code)});
    value.access->retryable = retryable(*value.access);
    return value;
}
inline Failure access_failure(std::string code, FailureKind kind) {
    return access_failure(transfer::move(code), kind, {});
}
inline Failure access_failure(std::string code) {
    return access_failure(transfer::move(code), FailureKind::provider);
}
inline Failure secret_failure(security::StoreFailure value, bool acquire) {
    if (acquire && value.code == security::StoreCode::missing)
        return access_failure("reauthorization_required");
    auto code = value.code == security::StoreCode::corrupt     ? "secret_store_corrupt"
                : value.code == security::StoreCode::uncertain ? "secret_store_outcome_unknown"
                                                               : "secret_store_unavailable";
    return access_failure(code, FailureKind::unavailable, "native secret transaction refused");
}
struct RefreshRejection {
    Failure failure;
    bool invalidate;
};
inline RefreshRejection refresh_failure(Failure original, shapes::ExchangeHead receipt,
                                        shapes::JoinState joined) {
    auto result =
        shapes::failure(original.kind, Extent::not_submitted, "native subscription refresh failed");
    if (joined == shapes::JoinState::unresolved || original.kind == FailureKind::transport ||
        original.kind == FailureKind::unavailable || original.kind == FailureKind::closed)
        result.access.emplace(
            AccessFailureEvidence{std::string(profile),
                                  "network_error",
                                  {},
                                  safe_field(std::exchange(receipt.request_id, {})),
                                  receipt.status});
    else if (receipt.status && *receipt.status >= 300)
        result.access.emplace(classify_provider(&original.provider_detail, receipt.status,
                                                std::exchange(receipt.request_id, {})));
    else
        result.access.emplace(
            AccessFailureEvidence{std::string(profile),
                                  "invalid_server_response",
                                  {},
                                  safe_field(std::exchange(receipt.request_id, {})),
                                  receipt.status});
    bool invalidate = terminal_refresh(result.access->code);
    if (invalidate)
        result.access->code.assign("reauthorization_required");
    result.access->retryable = retryable(*result.access);
    return {transfer::move(result), invalidate};
}
inline Failure classify_generation_failure(Failure value) {
    if (value.access)
        return value;
    auto provider = value.http_status.has_value() || value.kind == FailureKind::provider;
    auto evidence = provider ? classify_provider(&value.provider_detail, value.http_status, {})
                             : AccessFailureEvidence{std::string(profile), "request_failed"};
    if (!provider && value.diagnostic == "unexpected subscription tool namespace")
        evidence.code.assign("unexpected_tool_namespace");
    else if (!provider &&
             (value.kind == FailureKind::transport || value.kind == FailureKind::unavailable ||
              value.kind == FailureKind::closed || value.kind == FailureKind::protocol))
        evidence.code.assign(value.extent == Extent::not_submitted ? "network_error"
                                                                   : "request_outcome_unknown");
    evidence.retryable = retryable(evidence);
    value.access.emplace(transfer::move(evidence));
    // Access failures retain typed, bounded code/parameter/request identity;
    // never expose unfiltered authentication or provider body content.
    wire_json::replace(&value.provider_detail, nullptr);
    value.diagnostic_frames.release();
    return value;
}
inline void scrub_record(ir::Json* value) noexcept {
    if (!value->is_object())
        return;
    for (auto name : {"access_token", "refresh_token", "id_token"}) {
        auto field = value->find(name);
        if (field != value->end() && field->is_string()) {
            auto* token = &field->get_ref<std::string&>();
            if (!token->empty())
                OPENSSL_cleanse(token->data(), token->size());
        }
    }
}
inline AccessReply authorization(std::string token) {
    security::fernet::Cleansed value(transfer::move(token));
    auto key = persistence::sha256_text(value.value);
    if (!key.failure.ok())
        return access_failure("credential_binding_unavailable", FailureKind::unavailable);
    return AccessAuthorization{{{"Authorization", "Bearer " + value.value}},
                               persistence::hex(key.value)};
}
inline AccessReply decision_result(AccessDecision value) {
    if (auto* granted = std::get_if<AccessGranted>(&value))
        return authorization(std::exchange(granted->token, {}));
    if (auto* error = std::get_if<AccessError>(&value)) {
        auto failure = access_failure(std::exchange(error->code, {}));
        if (failure.access->code == quota_code)
            failure.access->pause = AccessPauseReceipt::persisted;
        return failure;
    }
    return access_failure("invalid_access_decision", FailureKind::protocol);
}
using RefreshResult = std::variant<ir::Json, Failure>;
inline RefreshResult decode_refresh(ir::Json value) noexcept {
    return value;
}
class AccessRun final {
    using Pin = LanePin<AccessRun>;
    using State = AccessMachine::State;
    using Event = AccessMachine::Event;
    using Done = std::function<void(AccessReply)>;
    using Invocation = lane::Invocation<Secret>;
    AccessMachine phase_;
    IoPort<SecretIo> store_;
    IoPort<HttpIo> http_;
    shapes::JsonExchangeOwner refresh_;
    // The parked exchange cannot hold a pin on its own owner. A drive lends it
    // the current receiver's pin only while executing start/resume. On a queued
    // pull, the next HTTP receiver is the only continuation retaining the run.
    struct Active {
        std::optional<Pin> owner;
    };
    using Route = flux_foundry::lite_ptr<Active>;
    std::optional<Route> route_;
    struct Drive {
        Route route;
        Drive(Route r, Pin self) : route(transfer::move(r)) {
            if (route->owner)
                shapes::json_exchange_invariant();
            route->owner.emplace(transfer::move(self));
        }
        ~Drive() {
            route->owner.reset();
        }
    };
    std::string account_;
    AccessIntent intent_;
    Done done_;
    SecretNumber id_{};
    ir::Json record_;
    std::optional<AccessReply> pending_;
    inline static const auto secret_flow =
        flux_foundry::make_blueprint<Invocation, portal::async_error>() |
        ff_static::await_inline<portal::ff::invocation_awaitable<Invocation>>() |
        flux_foundry::end();
    template <Event E> void advance() noexcept {
        if (!phase_.template dispatch<E>()) {
            std::fputs("native subscription access invariant\n", stderr);
            std::terminate();
        }
    }
    struct SecretReceiver {
        using value_type = flux_foundry::result_t<Secret, portal::async_error>;
        Pin owner;
        void emplace(value_type result) noexcept {
            owner->secret_joined(owner, transfer::move(result));
        }
    };
    void issue(Pin self, security::SecretCommand command) {
        auto runner = flux_foundry::make_fast_runner_view(secret_flow, SecretReceiver{self});
        runner(store_->exchange(transfer::move(command)));
    }
    void complete(AccessReply result) noexcept {
        scrub_record(&record_);
        wire_json::replace(&record_, nullptr);
        auto callback = std::exchange(done_, {});
        callback(transfer::move(result));
    }
    void release(Pin self, AccessReply outcome) {
        pending_.emplace(transfer::move(outcome));
        scrub_record(&record_);
        wire_json::replace(&record_, nullptr);
        advance<Event::Release>();
        issue(self, security::ReleaseSecret{id_});
    }
    void commit(Pin self, AccessReply outcome, ir::Json record) {
        pending_.emplace(transfer::move(outcome));
        auto encoded = record.dump();
        scrub_record(&record);
        wire_json::replace(&record_, nullptr);
        advance<Event::Commit>();
        issue(self, security::CommitSecret{id_, transfer::move(encoded)});
    }
    void resume_refresh(Pin self, http::Observation value) noexcept {
        if (!refresh_)
            shapes::json_exchange_invariant();
        auto exchange = std::exchange(refresh_, {});
        Drive active(*route_, self);
        exchange->resume(transfer::move(value));
        if (!exchange->settled())
            refresh_.reset(exchange.release());
    }
    void refresh(Pin self) {
        auto form = refresh_body(lease::access::make_ro(std::as_const(record_)));
        if (auto* error = std::get_if<AccessError>(&form)) {
            release(self, access_failure(std::exchange(error->code, {})));
            return;
        }
        advance<Event::Refresh>();
        http::Request request{"POST",
                              std::string(refresh_url),
                              {{"content-type", "application/x-www-form-urlencoded"}},
                              std::get<std::string>(transfer::move(form)),
                              http::Framing::bytes,
                              20'000,
                              4 * 1024 * 1024};
        route_.emplace(flux_foundry::in_place);
        auto callback = [route = *route_](RefreshResult value, shapes::JoinState joined,
                                          shapes::ExchangeHead head) noexcept {
            auto self = route->owner.value_or(Pin{});
            if (!self)
                shapes::json_exchange_invariant();
            self->refreshed(self, transfer::move(value), joined, transfer::move(head));
        };
        auto receiver = [route = *route_]() noexcept {
            auto self = route->owner.value_or(Pin{});
            if (!self)
                return http::ReceiverPin{};
            return http::owned_receiver(
                [self = transfer::move(self)](http::Observation value) noexcept {
                    self->resume_refresh(self, transfer::move(value));
                });
        };
        using Exchange = shapes::JsonExchange<RefreshResult, decode_refresh, decltype(callback),
                                              decltype(receiver), true>;
        auto exchange = image::create<shapes::JsonExchangePort, Exchange>(
            http_, transfer::move(callback), transfer::move(receiver));
        if (!exchange) {
            if (request.body && !request.body->empty())
                OPENSSL_cleanse(request.body->data(), request.body->size());
            refreshed(self, shapes::failure(FailureKind::unavailable), shapes::JoinState::joined,
                      {});
            return;
        }
        auto admission = http_->submit(transfer::move(request));
        if (auto* error = std::get_if<http::Failure>(&admission)) {
            refreshed(self, shapes::lower_failure(*error), shapes::JoinState::joined, {});
            return;
        }
        Drive active(*route_, self);
        exchange->start(std::get<http::RequestId>(admission));
        if (!exchange->settled())
            refresh_.reset(exchange.release());
    }
    void refreshed(Pin self, RefreshResult result, shapes::JoinState joined,
                   shapes::ExchangeHead head) noexcept {
        advance<Event::RefreshJoined>();
        if (std::holds_alternative<Failure>(result)) {
            auto error = refresh_failure(std::get<Failure>(transfer::move(result)),
                                         transfer::move(head), joined);
            if (error.invalidate)
                commit(self, transfer::move(error).failure,
                       clear_tokens(std::exchange(record_, {})));
            else
                release(self, transfer::move(error).failure);
            return;
        }
        if (joined != shapes::JoinState::joined) {
            release(self, access_failure("network_error", FailureKind::transport,
                                         "native subscription refresh outcome unresolved"));
            return;
        }
        auto tokens = std::get<ir::Json>(transfer::move(result));
        auto applied =
            apply_tokens(std::exchange(record_, {}), transfer::move(tokens), access_now());
        if (auto* error = std::get_if<AccessError>(&applied)) {
            auto failed = access_failure(std::exchange(error->code, {}));
            if (failed.access) {
                if (head.status)
                    failed.access->status.emplace(*head.status);
                else
                    failed.access->status.reset();
                failed.access->request_id.assign(safe_field(transfer::move(head).request_id));
            }
            release(self, transfer::move(failed));
            return;
        }
        auto updated = std::get<ir::Json>(transfer::move(applied));
        auto result_value = decision_result(assess(lease::access::make_ro(std::as_const(updated)),
                                                   account_, access_now(), false, false));
        commit(self, transfer::move(result_value), transfer::move(updated));
    }
    void acquired(Pin self, security::SecretAcquired receipt) {
        id_.value = receipt.id.value;
        advance<Event::Acquired>();
        security::fernet::Cleansed encoded(transfer::move(receipt).value);
        auto parsed = ir::parse_json(encoded.value);
        auto* record = std::get_if<ir::Json>(&parsed);
        if (!record || !record->is_object()) {
            release(self, access_failure("reauthorization_required"));
            return;
        }
        wire_json::replace(&record_, std::get<ir::Json>(transfer::move(parsed)));
        if (intent_ != AccessIntent::authorize) {
            if (record_.empty()) {
                release(self, AccessChanged{});
                return;
            }
            if (!equals(&record_, "auth_provider", profile) ||
                !equals(&record_, "issuer", issuer) || !equals(&record_, "client_id", account_)) {
                release(self, access_failure("reauthorization_required"));
                return;
            }
            if (!valid_flag(&record_, "usage_paused")) {
                release(self, access_failure("reauthorization_required"));
                return;
            }
            if (intent_ == AccessIntent::resume && !flag(&record_, "usage_paused")) {
                release(self, AccessChanged{});
                return;
            }
            commit(self, AccessChanged{true},
                   change_pause(std::exchange(record_, {}), intent_ == AccessIntent::pause));
            return;
        }
        auto decision = assess(lease::access::make_ro(std::as_const(record_)), account_,
                               access_now(), false, true);
        if (std::holds_alternative<RefreshNeeded>(decision))
            refresh(self);
        else
            release(self, decision_result(transfer::move(decision)));
    }
    void secret_joined(Pin self,
                       flux_foundry::result_t<Secret, portal::async_error> result) noexcept {
        auto phase = phase_.state();
        if (phase == State::Acquiring) {
            if (result.has_value()) {
                auto value = transfer::move(result).value();
                if (std::holds_alternative<security::SecretAcquired>(value)) {
                    acquired(self, std::get<security::SecretAcquired>(transfer::move(value)));
                    return;
                }
                advance<Event::AcquireFailed>();
                if (auto* failed = std::get_if<security::StoreFailure>(&value)) {
                    if (intent_ != AccessIntent::authorize &&
                        failed->code == security::StoreCode::missing)
                        complete(AccessChanged{});
                    else
                        complete(secret_failure(*failed, true));
                } else
                    complete(access_failure("invalid_secret_receipt", FailureKind::protocol));
            } else {
                advance<Event::AcquireFailed>();
                complete(access_failure("secret_store_unavailable", FailureKind::unavailable));
            }
            return;
        }
        if (phase != State::Committing && phase != State::Releasing) {
            std::fputs("native access unsolicited secret receipt\n", stderr);
            std::terminate();
        }
        auto outcome = *std::exchange(pending_, std::nullopt);
        if (!result.has_value()) {
            auto abandoned = store_->abandon_unsubmitted(id_);
            outcome.emplace<Failure>(access_failure(abandoned ? "secret_store_release_unresolved"
                                                              : "secret_store_unavailable",
                                                    FailureKind::unavailable));
        } else {
            auto value = transfer::move(result).value();
            if (auto* failed = std::get_if<security::StoreFailure>(&value))
                outcome.emplace<Failure>(secret_failure(*failed, false));
            else if (phase == State::Committing) {
                auto* committed = std::get_if<security::SecretCommitted>(&value);
                if (!committed || committed->id.value != id_.value)
                    outcome.emplace<Failure>(
                        access_failure("invalid_secret_commit_receipt", FailureKind::protocol));
            } else {
                auto* released = std::get_if<security::SecretReleased>(&value);
                if (!released || released->id.value != id_.value)
                    outcome.emplace<Failure>(
                        access_failure("invalid_secret_release_receipt", FailureKind::protocol));
            }
        }
        id_.value = 0;
        advance<Event::Settled>();
        complete(transfer::move(outcome));
    }

  public:
    AccessRun(IoPort<SecretIo> store, IoPort<HttpIo> http, std::string account, AccessIntent intent,
              Done done)
        : store_(transfer::move(store)), http_(transfer::move(http)),
          account_(transfer::move(account)), intent_(intent), done_(transfer::move(done)) {}
    ~AccessRun() {
        scrub_record(&record_);
    }
    void start(Pin self) {
        issue(self, security::AcquireSecret{{"pal.chatgpt", account_}, 20'000});
    }
};
class SubscriptionAccess final {
    struct Profile {
        IoPort<SecretIo> store_;
        IoPort<HttpIo> http_;
        std::string account_;
    };
    using Pin = flux_foundry::lite_ptr<Profile const>;
    Pin profile_;

  public:
    SubscriptionAccess(IoPort<SecretIo> store, IoPort<HttpIo> http, std::string account)
        : profile_(flux_foundry::in_place,
                   Profile{transfer::move(store), transfer::move(http), transfer::move(account)}) {}
    lane::Invocation<AccessSelectionResult> user_selected() {
        return lane::Invocation<AccessSelectionResult>::bind(
            profile_, [](Pin owner, auto token) noexcept {
                auto run = LanePin<AccessRun>::make(
                    owner->store_, owner->http_, owner->account_, AccessIntent::resume,
                    [token = transfer::move(token)](AccessReply result) noexcept {
                        AccessSelectionResult selection =
                            access_failure("invalid_access_receipt", FailureKind::protocol);
                        if (std::holds_alternative<Failure>(result))
                            selection.emplace<Failure>(std::get<Failure>(transfer::move(result)));
                        else if (auto* changed = std::get_if<AccessChanged>(&result))
                            selection.emplace<AccessSelectionDisposition>(
                                changed->changed ? AccessSelectionDisposition::rearmed
                                                 : AccessSelectionDisposition::no_change);
                        token.finish(
                            portal::async_result<AccessSelectionResult>(transfer::move(selection)));
                    });
                run->start(run);
                return portal::async_submission::accept();
            });
    }
    lane::Invocation<AccessReply> exchange(AccessIntent intent) {
        return lane::Invocation<AccessReply>::bind(
            profile_, [intent](Pin owner, auto token) noexcept {
                auto run = LanePin<AccessRun>::make(
                    owner->store_, owner->http_, owner->account_, intent,
                    [token = transfer::move(token)](AccessReply result) noexcept {
                        token.finish(portal::async_result<AccessReply>(transfer::move(result)));
                    });
                run->start(run);
                return portal::async_submission::accept();
            });
    }
};
}
