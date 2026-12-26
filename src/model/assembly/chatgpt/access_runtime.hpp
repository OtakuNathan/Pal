#pragma once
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
  struct Rules {
    template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, AccessMachine&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(AccessMachine::validate_rulebook());
inline double access_now() noexcept { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }
inline std::string safe_field(std::string field) {
  if(field.size() > 160) return {};
  for(char c : field)
    if(!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':' || c == '[' || c == ']'))
      return {};
  return field;
}
inline std::string json_field(ir::Json const& object, std::string_view key) {
  if(!object.is_object()) return {};
  auto found = object.find(key);
  return found != object.end() && found->is_string() ? safe_field(found->get<std::string>()) : std::string{};
}
inline AccessFailureEvidence classify_provider(lease::access::shared_access<ir::Json const> payload, std::optional<unsigned> status = {},
                                               std::string request = {}) {
  return payload.read([status, request = std::move(request)](ir::Json const& raw) mutable {
    AccessFailureEvidence evidence{std::string(profile), "request_failed", {}, safe_field(std::move(request)), status};
    auto const* body = &raw;
    if(raw.is_object()) {
      if(auto type = raw.find("type"); type != raw.end() && *type == "response.incomplete") {
        evidence.code = "response_incomplete";
        return evidence;
      }
      if(auto nested = raw.find("response"); nested != raw.end() && nested->is_object()) body = std::addressof(*nested);
    }
    if(body->is_object()) {
      auto const* detail = body;
      if(auto error = body->find("error"); error != body->end()) {
        if(error->is_object()) detail = std::addressof(*error);
        else if(error->is_string()) {
          auto code = safe_field(error->get<std::string>());
          if(!code.empty()) evidence.code = std::move(code);
        }
      }
      auto code = json_field(*detail, "code");
      if(!code.empty()) evidence.code = std::move(code);
      evidence.parameter = json_field(*detail, "param");
      if(evidence.request_id.empty()) evidence.request_id = json_field(*body, "request_id");
    }
    return evidence;
  });
}
inline bool retryable(AccessFailureEvidence evidence) {
  return evidence.code == "network_error" || evidence.code == "subscription_sharing_usage_unavailable" ||
         evidence.code == "subscription_sharing_user_unavailable" || (evidence.status && *evidence.status >= 500);
}
inline Failure access_failure(std::string code, FailureKind kind = FailureKind::provider, std::string diagnostic = {}) {
  auto value = shapes::failure(kind, Extent::not_submitted, std::move(diagnostic));
  value.access = AccessFailureEvidence{std::string(profile), std::move(code)};
  value.access->retryable = retryable(*value.access);
  return value;
}
inline Failure secret_failure(security::StoreFailure value, bool acquire = false) {
  if(acquire && value.code == security::StoreCode::missing) return access_failure("reauthorization_required");
  auto code = value.code == security::StoreCode::corrupt     ? "secret_store_corrupt"
              : value.code == security::StoreCode::uncertain ? "secret_store_outcome_unknown"
                                                             : "secret_store_unavailable";
  return access_failure(code, FailureKind::unavailable, "native secret transaction refused");
}
struct RefreshRejection {
  Failure failure;
  bool invalidate;
};
inline RefreshRejection refresh_failure(Failure original, shapes::ExchangeHead receipt, shapes::JoinState joined) {
  auto result = shapes::failure(original.kind, Extent::not_submitted, "native subscription refresh failed");
  if(joined == shapes::JoinState::unresolved || original.kind == FailureKind::transport || original.kind == FailureKind::unavailable ||
     original.kind == FailureKind::closed)
    result.access = AccessFailureEvidence{std::string(profile), "network_error", {}, safe_field(std::move(receipt.request_id)), receipt.status};
  else if(receipt.status && *receipt.status >= 300)
    result.access =
        classify_provider(lease::access::make_ro(static_cast<ir::Json const&>(original.provider_detail)), receipt.status, std::move(receipt.request_id));
  else result.access = AccessFailureEvidence{std::string(profile), "invalid_server_response", {}, safe_field(std::move(receipt.request_id)), receipt.status};
  bool invalidate = terminal_refresh(result.access->code);
  if(invalidate) result.access->code = "reauthorization_required";
  result.access->retryable = retryable(*result.access);
  return {std::move(result), invalidate};
}
inline Failure classify_generation_failure(Failure value) {
  if(value.access) return value;
  AccessFailureEvidence evidence{std::string(profile), "request_failed"};
  if(value.http_status || value.kind == FailureKind::provider)
    evidence = classify_provider(lease::access::make_ro(static_cast<ir::Json const&>(value.provider_detail)), value.http_status);
  else if(value.diagnostic == "unexpected subscription tool namespace") evidence.code = "unexpected_tool_namespace";
  else if(value.kind == FailureKind::transport || value.kind == FailureKind::unavailable || value.kind == FailureKind::closed ||
          value.kind == FailureKind::protocol)
    evidence.code = value.extent == Extent::not_submitted ? "network_error" : "request_outcome_unknown";
  evidence.retryable = retryable(evidence);
  value.access = std::move(evidence);
  // Access failures retain typed, bounded code/parameter/request identity;
  // never expose unfiltered authentication or provider body content.
  value.provider_detail = nullptr;
  value.diagnostic_frames = {};
  return value;
}
inline void scrub_record(ir::Json& value) noexcept {
  if(!value.is_object()) return;
  for(auto name : {"access_token", "refresh_token", "id_token"}) {
    auto field = value.find(name);
    if(field != value.end() && field->is_string()) {
      auto& token = field->get_ref<std::string&>();
      if(!token.empty()) OPENSSL_cleanse(token.data(), token.size());
    }
  }
}
inline AccessReply authorization(std::string token) {
  security::fernet::Cleansed value(std::move(token));
  auto key = persistence::sha256_text(value.value);
  if(!key.failure.ok()) return access_failure("credential_binding_unavailable", FailureKind::unavailable);
  return AccessAuthorization{{{"Authorization", "Bearer " + value.value}}, persistence::hex(key.value)};
}
inline AccessReply decision_result(AccessDecision value) {
  if(auto* granted = std::get_if<AccessGranted>(&value)) return authorization(std::move(granted->token));
  if(auto* error = std::get_if<AccessError>(&value)) {
    auto failure = access_failure(std::move(error->code));
    if(failure.access->code == quota_code) failure.access->pause = AccessPauseReceipt::persisted;
    return failure;
  }
  return access_failure("invalid_access_decision", FailureKind::protocol);
}
using RefreshResult = std::variant<ir::Json, Failure>;
inline RefreshResult decode_refresh(ir::Json value) noexcept { return value; }
class AccessRun final {
  using Pin = LanePin<AccessRun>;
  using State = AccessMachine::State;
  using Event = AccessMachine::Event;
  using Done = std::function<void(AccessReply)>;
  using Invocation = lane::Invocation<Secret>;
  AccessMachine phase_;
  IoPort<SecretIo> store_;
  IoPort<HttpIo> http_;
  std::unique_ptr<shapes::JsonExchangeBase> refresh_;
  // The parked exchange cannot hold a pin on its own owner. A drive lends it
  // the current receiver's pin only while executing start/resume. On a queued
  // pull, the next HTTP receiver is the only continuation retaining the run.
  struct Active {
    Pin owner;
  };
  using Route = flux_foundry::lite_ptr<Active>;
  Route route_;
  struct Drive {
    Route route;
    Drive(Route r, Pin self) : route(transfer::move(r)) {
      if(route->owner) shapes::json_exchange_invariant();
      route->owner = transfer::move(self);
    }
    ~Drive() { route->owner = Pin{}; }
  };
  std::string account_;
  AccessIntent intent_;
  Done done_;
  SecretNumber id_{};
  ir::Json record_;
  std::optional<AccessReply> pending_;
  inline static const auto secret_flow = flux_foundry::make_blueprint<Invocation, portal::async_error>() |
                                         ff_static::await_inline<portal::ff::invocation_awaitable<Invocation>>() | flux_foundry::end();
  template <Event E> void advance() noexcept {
    if(!phase_.template dispatch<E>()) {
      std::fputs("native subscription access invariant\n", stderr);
      std::terminate();
    }
  }
  struct SecretReceiver {
    using value_type = flux_foundry::result_t<Secret, portal::async_error>;
    Pin owner;
    void emplace(value_type&& result) noexcept { owner->secret_joined(owner, std::move(result)); }
  };
  void issue(Pin self, security::SecretCommand command) {
    auto runner = flux_foundry::make_fast_runner_view(secret_flow, SecretReceiver{self});
    runner(store_->exchange(std::move(command)));
  }
  void complete(AccessReply result) noexcept {
    scrub_record(record_);
    record_ = nullptr;
    auto callback = std::move(done_);
    callback(std::move(result));
  }
  void release(Pin self, AccessReply outcome) {
    pending_.emplace(std::move(outcome));
    scrub_record(record_);
    record_ = nullptr;
    advance<Event::Release>();
    issue(self, security::ReleaseSecret{id_});
  }
  void commit(Pin self, AccessReply outcome, ir::Json record) {
    pending_.emplace(std::move(outcome));
    auto encoded = record.dump();
    scrub_record(record);
    record_ = nullptr;
    advance<Event::Commit>();
    issue(self, security::CommitSecret{id_, std::move(encoded)});
  }
  void resume_refresh(Pin self, http::Observation value) noexcept {
    if(!refresh_) shapes::json_exchange_invariant();
    auto exchange = std::move(refresh_);
    Drive active(route_, self);
    exchange->resume(std::move(value));
    if(!exchange->settled()) refresh_ = std::move(exchange);
  }
  void refresh(Pin self) {
    auto form = refresh_body(lease::access::make_ro(static_cast<ir::Json const&>(record_)));
    if(auto* error = std::get_if<AccessError>(&form)) {
      release(self, access_failure(std::move(error->code)));
      return;
    }
    advance<Event::Refresh>();
    http::Request request{
        "POST", std::string(refresh_url), {{"content-type", "application/x-www-form-urlencoded"}}, std::move(std::get<std::string>(form)), http::Framing::bytes,
        20'000, 4 * 1024 * 1024};
    route_ = flux_foundry::make_lite_ptr<Active>();
    auto callback = [route = route_](RefreshResult value, shapes::JoinState joined, shapes::ExchangeHead head) noexcept {
      auto self = route->owner;
      if(!self) shapes::json_exchange_invariant();
      self->refreshed(self, std::move(value), joined, std::move(head));
    };
    auto receiver = [route = route_]() noexcept {
      auto self = route->owner;
      if(!self) return http::ReceiverPin{};
      return http::owned_receiver([self = std::move(self)](http::Observation&& value) noexcept { self->resume_refresh(self, std::move(value)); });
    };
    using Exchange = shapes::JsonExchange<RefreshResult, decode_refresh, decltype(callback), decltype(receiver), true>;
    auto exchange = std::unique_ptr<Exchange>(new(std::nothrow) Exchange(http_, std::move(callback), std::move(receiver)));
    if(!exchange) {
      if(request.body && !request.body->empty()) OPENSSL_cleanse(request.body->data(), request.body->size());
      refreshed(self, shapes::failure(FailureKind::unavailable), shapes::JoinState::joined, {});
      return;
    }
    auto admission = http_->submit(std::move(request));
    if(auto* error = std::get_if<http::Failure>(&admission)) {
      refreshed(self, shapes::lower_failure(*error), shapes::JoinState::joined, {});
      return;
    }
    Drive active(route_, self);
    exchange->start(std::get<http::RequestId>(admission));
    if(!exchange->settled()) refresh_ = std::move(exchange);
  }
  void refreshed(Pin self, RefreshResult result, shapes::JoinState joined, shapes::ExchangeHead head) noexcept {
    advance<Event::RefreshJoined>();
    if(auto* failed = std::get_if<Failure>(&result)) {
      auto error = refresh_failure(std::move(*failed), std::move(head), joined);
      if(error.invalidate) commit(self, std::move(error.failure), clear_tokens(std::move(record_)));
      else release(self, std::move(error.failure));
      return;
    }
    if(joined != shapes::JoinState::joined) {
      release(self, access_failure("network_error", FailureKind::transport, "native subscription refresh outcome unresolved"));
      return;
    }
    auto tokens = std::move(std::get<ir::Json>(result));
    auto applied = apply_tokens(std::move(record_), std::move(tokens), access_now());
    if(auto* error = std::get_if<AccessError>(&applied)) {
      auto failed = access_failure(std::move(error->code));
      if(failed.access) {
        failed.access->status = head.status;
        failed.access->request_id = safe_field(std::move(head.request_id));
      }
      release(self, std::move(failed));
      return;
    }
    auto updated = std::move(std::get<ir::Json>(applied));
    auto result_value = decision_result(assess(lease::access::make_ro(static_cast<ir::Json const&>(updated)), account_, access_now(), false, false));
    commit(self, std::move(result_value), std::move(updated));
  }
  void acquired(Pin self, security::SecretAcquired receipt) {
    id_ = receipt.id;
    advance<Event::Acquired>();
    security::fernet::Cleansed encoded(std::move(receipt.value));
    auto parsed = ir::parse_json(encoded.value);
    auto* record = std::get_if<ir::Json>(&parsed);
    if(!record || !record->is_object()) {
      release(self, access_failure("reauthorization_required"));
      return;
    }
    record_ = std::move(*record);
    if(intent_ != AccessIntent::authorize) {
      if(record_.empty()) {
        release(self, AccessChanged{});
        return;
      }
      if(!equals(record_, "auth_provider", profile) || !equals(record_, "issuer", issuer) || !equals(record_, "client_id", account_)) {
        release(self, access_failure("reauthorization_required"));
        return;
      }
      if(!valid_flag(record_, "usage_paused")) {
        release(self, access_failure("reauthorization_required"));
        return;
      }
      if(intent_ == AccessIntent::resume && !flag(record_, "usage_paused")) {
        release(self, AccessChanged{});
        return;
      }
      commit(self, AccessChanged{true}, change_pause(std::move(record_), intent_ == AccessIntent::pause));
      return;
    }
    auto decision = assess(lease::access::make_ro(static_cast<ir::Json const&>(record_)), account_, access_now());
    if(std::holds_alternative<RefreshNeeded>(decision)) refresh(self);
    else release(self, decision_result(std::move(decision)));
  }
  void secret_joined(Pin self, flux_foundry::result_t<Secret, portal::async_error> result) noexcept {
    auto phase = phase_.state();
    if(phase == State::Acquiring) {
      if(result.has_value()) {
        auto value = std::move(result.value());
        if(auto* opened = std::get_if<security::SecretAcquired>(&value)) {
          acquired(self, std::move(*opened));
          return;
        }
        advance<Event::AcquireFailed>();
        if(auto* failed = std::get_if<security::StoreFailure>(&value)) {
          if(intent_ != AccessIntent::authorize && failed->code == security::StoreCode::missing) complete(AccessChanged{});
          else complete(secret_failure(*failed, true));
        } else complete(access_failure("invalid_secret_receipt", FailureKind::protocol));
      } else {
        advance<Event::AcquireFailed>();
        complete(access_failure("secret_store_unavailable", FailureKind::unavailable));
      }
      return;
    }
    if(phase != State::Committing && phase != State::Releasing) {
      std::fputs("native access unsolicited secret receipt\n", stderr);
      std::terminate();
    }
    auto outcome = std::move(*pending_);
    pending_.reset();
    if(!result.has_value()) {
      auto abandoned = store_->abandon_unsubmitted(id_);
      outcome = access_failure(abandoned ? "secret_store_release_unresolved" : "secret_store_unavailable", FailureKind::unavailable);
    } else {
      auto value = std::move(result.value());
      if(auto* failed = std::get_if<security::StoreFailure>(&value)) outcome = secret_failure(*failed);
      else if(phase == State::Committing) {
        auto* committed = std::get_if<security::SecretCommitted>(&value);
        if(!committed || committed->id.value != id_.value) outcome = access_failure("invalid_secret_commit_receipt", FailureKind::protocol);
      } else {
        auto* released = std::get_if<security::SecretReleased>(&value);
        if(!released || released->id.value != id_.value) outcome = access_failure("invalid_secret_release_receipt", FailureKind::protocol);
      }
    }
    id_ = {};
    advance<Event::Settled>();
    complete(std::move(outcome));
  }

public:
  AccessRun(IoPort<SecretIo> store, IoPort<HttpIo> http, std::string account, AccessIntent intent, Done done)
      : store_(std::move(store)), http_(std::move(http)), account_(std::move(account)), intent_(intent), done_(std::move(done)) {}
  ~AccessRun() { scrub_record(record_); }
  void start(Pin self) { issue(self, security::AcquireSecret{{"pal.chatgpt", account_}, 20'000}); }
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
      : profile_(flux_foundry::in_place, Profile{transfer::move(store), transfer::move(http), transfer::move(account)}) {}
  lane::Invocation<AccessSelectionResult> user_selected() {
    return lane::Invocation<AccessSelectionResult>::bind(profile_, [](Pin owner, auto token) mutable noexcept {
      auto run = LanePin<AccessRun>::make(owner->store_, owner->http_, owner->account_, AccessIntent::resume,
                                          [token = std::move(token)](AccessReply result) mutable noexcept {
                                            AccessSelectionResult selection = access_failure("invalid_access_receipt", FailureKind::protocol);
                                            if(auto* failure = std::get_if<Failure>(&result)) selection = std::move(*failure);
                                            else if(auto* changed = std::get_if<AccessChanged>(&result))
                                              selection = changed->changed ? AccessSelectionDisposition::rearmed : AccessSelectionDisposition::no_change;
                                            token.finish(portal::async_result<AccessSelectionResult>(std::move(selection)));
                                          });
      run->start(run);
      return portal::async_submission::accept();
    });
  }
  lane::Invocation<AccessReply> exchange(AccessIntent intent) {
    return lane::Invocation<AccessReply>::bind(profile_, [intent](Pin owner, auto token) mutable noexcept {
      auto run =
          LanePin<AccessRun>::make(owner->store_, owner->http_, owner->account_, intent, [token = std::move(token)](AccessReply result) mutable noexcept {
            token.finish(portal::async_result<AccessReply>(std::move(result)));
          });
      run->start(run);
      return portal::async_submission::accept();
    });
  }
};
}
