#pragma once
#include "pending_command.hpp"
#include "../../include/pal_native/storage/owner.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "pal_native/model_assembly.hpp"
#include "../../security/secret_port.hpp"
#include "../shapes/model_failure.hpp"
#include "pal_native/static_flow.hpp"
#include <portal/extensions/flux_foundry/async.h>
#include <cstdlib>
#include <deque>
#define SM_DEF "api_key_read_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "api_key_binding_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::api_key {

// Separate generated machines for physical secret settlement and publication.
struct ReadMachine final : jacquard::ApiKeyReadPhase::Machine<ReadMachine> {
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
struct BindingMachine final : jacquard::ApiKeyBindingPhase::Machine<BindingMachine> {
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(ReadMachine::validate_rulebook());
static_assert(BindingMachine::validate_rulebook());

inline Failure refused(std::string diagnostic, FailureKind kind) {
    return shapes::failure(kind, Extent::not_submitted, transfer::move(diagnostic));
}
inline Failure refused(std::string diagnostic) {
    return refused(transfer::move(diagnostic), FailureKind::unavailable);
}
inline Failure missing_key() {
    auto value = refused("native API key unavailable or invalid");
    value.access.emplace(AccessFailureEvidence{"api_key_ref", "credential_unavailable"});
    return value;
}
inline Failure store_refused(security::StoreFailure value) {
    if (value.code == security::StoreCode::missing)
        return missing_key();
    if (value.code == security::StoreCode::corrupt)
        return refused("native API key store corrupt");
    return refused("native API key store unavailable");
}
struct AccessSpec {
    std::string environment, header, prefix;
    security::SecretRef ref;
};
using KeyResult = std::variant<std::string, Failure>;
template <class R>
inline const auto flow =
    flux_foundry::make_blueprint<lane::Invocation<R>, portal::async_error>() |
    ff_static::await_inline<portal::ff::invocation_awaitable<lane::Invocation<R>>>() |
    flux_foundry::end();
template <class R, class Handler> struct InlineReceiver {
    using value_type = flux_foundry::result_t<R, portal::async_error>;
    Handler handler;
    void emplace(value_type value) noexcept {
        handler(transfer::move(value));
    }
};
template <class R, class Handler> void invoke(lane::Invocation<R> operation, Handler handler) {
    static_assert(std::is_nothrow_copy_constructible_v<Handler>,
                  "API key continuation must carry only the context and completion token");
    auto runner = flux_foundry::make_fast_runner_view(
        flow<R>, InlineReceiver<R, Handler>{transfer::move(handler)});
    runner(transfer::move(operation));
}

// The binding context owns this state. An FF receipt carries a
// context lifetime pin, never a second owner of the secret transaction.
class ReadRun final {
    using Event = ReadMachine::Event;
    using State = ReadMachine::State;
    ReadMachine phase_;
    security::SecretNumber id_{};
    security::fernet::Cleansed<std::string> key_{std::string{}};
    template <Event E> void advance() noexcept {
        if (!phase_.template dispatch<E>())
            std::terminate();
    }

  public:
    using Step = std::variant<security::ReleaseSecret, KeyResult>;
    Step joined(flux_foundry::result_t<security::SecretReply, portal::async_error> result,
                security::SecretIo* store) {
        if (phase_.state() == State::Acquiring) {
            if (result.has_value()) {
                auto reply = transfer::move(result).value();
                if (auto* acquired = std::get_if<security::SecretAcquired>(&reply)) {
                    id_.value = acquired->id.value;
                    key_.value.assign(std::exchange(acquired->value, {}));
                    advance<Event::Acquired>();
                    return security::ReleaseSecret{id_};
                }
                advance<Event::AcquireFailed>();
                if (auto* failed = std::get_if<security::StoreFailure>(&reply))
                    return KeyResult(store_refused(*failed));
                return KeyResult(
                    refused("invalid API key acquisition receipt", FailureKind::protocol));
            }
            advance<Event::AcquireFailed>();
            return KeyResult(refused("native API key acquisition unavailable"));
        }
        if (phase_.state() != State::Releasing)
            std::terminate();
        KeyResult outcome = refused("native API key release unavailable");
        if (!result.has_value()) {
            auto ignored = store->abandon_unsubmitted(id_);
            if (ignored)
                outcome.emplace<Failure>(refused("native API key release unresolved"));
        } else {
            auto reply = transfer::move(result).value();
            if (auto* released = std::get_if<security::SecretReleased>(&reply);
                released && released->id.value == id_.value)
                outcome.emplace<std::string>(std::exchange(key_.value, {}));
            else if (auto* failed = std::get_if<security::StoreFailure>(&reply))
                outcome.emplace<Failure>(store_refused(*failed));
            else
                outcome.emplace<Failure>(
                    refused("invalid API key release receipt", FailureKind::protocol));
        }
        id_.value = 0;
        advance<Event::Settled>();
        return outcome;
    }
};

// Model-owned authorization decorator, below the immutable shape service
// but above the resident's dumb transport. Shape validation happens at
// mount, before the old published generation can be replaced. The only
// runtime operation here is adding an already authorized typed header.
class AuthorizedHttp final {
    IoPort<HttpIo> lower_;
    std::optional<http::Header> header_;

  public:
    explicit AuthorizedHttp(IoPort<HttpIo> lower) : lower_(transfer::move(lower)) {}
    ~AuthorizedHttp() {
        if (header_ && !header_->value.empty())
            OPENSSL_cleanse(header_->value.data(), header_->value.size());
    }
    bool publish(http::Header value) {
        if (header_)
            return false;
        header_.emplace(transfer::move(value));
        return true;
    }
    http::Admission submit(http::Request request) noexcept {
        if (!header_)
            return http::Failure{http::FailureKind::unavailable,
                                 http::SubmissionExtent::not_connected};
        for (auto header = request.headers.cbegin(); header != request.headers.cend(); ++header) {
            if (header->name.size() != header_->name.size())
                continue;
            bool match = true;
            for (std::size_t i = 0; i < header->name.size(); ++i) {
                auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
                if (lower(header->name[i]) != lower(header_->name[i])) {
                    match = false;
                    break;
                }
            }
            if (match)
                return http::Failure{http::FailureKind::invalid_request,
                                     http::SubmissionExtent::not_connected};
        }
        request.headers.push_back(*header_);
        return lower_->submit(transfer::move(request));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept {
        return lower_->next(id, transfer::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept {
        return lower_->cancel(id);
    }
};

// All first callers wait for a single credential resolution. The validated
// shape never sees key material, and cannot submit until its model image
// releases the secret transaction and publishes the immutable auth header.
class AccessService final {
    struct Context {
        using State = BindingMachine::State;
        using Event = BindingMachine::Event;
        using Ready = std::function<void(std::optional<Failure>)>;
        BindingMachine phase;
        IoPort<security::SecretIo> secrets;
        flux_foundry::lite_ptr<AuthorizedHttp> authorized;
        AccessSpec access;
        OwnedService inner;
        std::deque<Ready> waiting;
        std::optional<ReadRun> read_run;
        std::size_t forwarding = 0;
        template <Event E> void advance() noexcept {
            if (!phase.template dispatch<E>())
                std::terminate();
        }
        Context(OwnedService service, IoPort<security::SecretIo> store,
                flux_foundry::lite_ptr<AuthorizedHttp> carrier, AccessSpec spec)
            : secrets(transfer::move(store)), authorized(transfer::move(carrier)),
              access(transfer::move(spec)), inner(transfer::move(service)) {}
        void publish(KeyResult outcome) {
            std::optional<Failure> failure;
            if (std::holds_alternative<Failure>(outcome))
                failure.emplace(std::get<Failure>(transfer::move(outcome)));
            else {
                security::fernet::Cleansed key(std::get<std::string>(transfer::move(outcome)));
                if (key.value.empty() || key.value.find_first_of("\r\n") != key.value.npos ||
                    key.value.find('\0') != key.value.npos)
                    failure.emplace(missing_key());
                else {
                    if (authorized->publish({access.header, access.prefix + key.value}))
                        advance<Event::Publish>();
                    else {
                        failure.emplace(
                            refused("native API key publication refused", FailureKind::protocol));
                        advance<Event::Refuse>();
                    }
                }
            }
            if (phase.state() == State::Resolving)
                advance<Event::ResolveFailed>();
            auto pending = std::exchange(waiting, {});
            for (auto callback = pending.begin(); callback != pending.end(); ++callback)
                (*callback)(failure);
        }
        void issue_key(LanePin<Context> self, security::SecretCommand value) {
            invoke(secrets->exchange(transfer::move(value)), [self](auto result) noexcept {
                if (!self->read_run)
                    std::terminate();
                auto step = self->read_run->joined(transfer::move(result), self->secrets.get());
                if (auto* release = std::get_if<security::ReleaseSecret>(&step))
                    self->issue_key(self, *release);
                else {
                    self->read_run.reset();
                    self->publish(std::get<KeyResult>(transfer::move(step)));
                }
            });
        }
        void ready(LanePin<Context> self, Ready callback) {
            if (phase.state() == State::Bound) {
                callback({});
                return;
            }
            if (phase.state() == State::Refused) {
                callback(
                    refused("native credential-bound shape refused", FailureKind::invalid_request));
                return;
            }
            if (waiting.size() >= 128) {
                callback(refused("native API key binding capacity"));
                return;
            }
            waiting.push_back(transfer::move(callback));
            if (phase.state() == State::Resolving)
                return;
            advance<Event::Resolve>();
            if (auto value = std::getenv(access.environment.c_str()); value && *value) {
                publish(std::string(value));
                return;
            }
            if (read_run)
                std::terminate();
            read_run.emplace();
            issue_key(self, security::AcquireSecret{access.ref, 20000});
        }
        bool drained() const noexcept {
            return phase.state() != State::Resolving && !read_run && waiting.empty() &&
                   forwarding == 0 && (!inner || inner->quiescent());
        }
    };
    LanePin<Context> context_;
    template <class R, class A>
    lane::Invocation<R> route(A command, lane::Invocation<R> (Service::*method)(A)) {
        return lane::Invocation<R>::bind(
            context_,
            assembly::PendingCommand{
                transfer::move(command),
                [method](A command, LanePin<Context> ctx, auto done) noexcept {
                    // A never-authorized service has no transport/cache carrier to retire.
                    if constexpr (std::is_same_v<A, DeactivateTransport> ||
                                  std::is_same_v<A, RetireCacheTurn>) {
                        if (ctx->phase.state() != BindingMachine::State::Bound) {
                            if constexpr (std::is_same_v<A, DeactivateTransport>)
                                done.finish(portal::async_result<R>(R(Joined{})));
                            else
                                done.finish(portal::async_result<R>(R(CacheTurnRetired{})));
                            return portal::async_submission::accept();
                        }
                    }
                    if constexpr (std::is_same_v<A, Next> || std::is_same_v<A, Close> ||
                                  std::is_same_v<A, Cancel> || std::is_same_v<A, DropKeepalive> ||
                                  std::is_same_v<A, PrepareKeepalive>) {
                        if (ctx->phase.state() != BindingMachine::State::Bound) {
                            done.finish(portal::async_result<R>(
                                R(refused("native API key service has no admitted operation",
                                          FailureKind::invalid_request))));
                            return portal::async_submission::accept();
                        }
                    }
                    auto authorized = [owner = ctx, method, done = transfer::move(done)](
                                          A command, std::optional<Failure> error) noexcept {
                        if (error) {
                            done.finish(portal::async_result<R>(R(*transfer::move(error))));
                            return;
                        }
                        ++owner->forwarding;
                        invoke(((*owner->inner).*method)(transfer::move(command)),
                               [owner, done](auto value) noexcept {
                                   --owner->forwarding;
                                   if (value.has_value())
                                       done.finish(
                                           portal::async_result<R>(transfer::move(value).value()));
                                   else
                                       done.finish(portal::async_result<R>(R(shapes::failure(
                                           FailureKind::unavailable, Extent::unknown,
                                           "native API key shape invocation refused"))));
                               });
                    };
                    ctx->ready(ctx, assembly::PendingCommand{transfer::move(command),
                                                             transfer::move(authorized)});
                    return portal::async_submission::accept();
                }});
    }

  public:
    AccessService(OwnedService service, IoPort<security::SecretIo> secrets,
                  flux_foundry::lite_ptr<AuthorizedHttp> carrier, AccessSpec access)
        : context_(LanePin<Context>::make(transfer::move(service), transfer::move(secrets),
                                          transfer::move(carrier), transfer::move(access))) {}
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    lane::Invocation<Result> Name(Argument command) {                                              \
        return route(transfer::move(command), &Service::Name);                                     \
    }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
    bool quiescent() const noexcept {
        return context_->drained();
    }
};
inline void destroy(Service* service) noexcept {
    Service::destroy(service);
}
inline ServiceBinding bind(EndpointConfig config, IoPorts ports, ShapeFactory shape) noexcept {
    auto option = config.model_options.find("api_key_access");
    if (option == config.model_options.end())
        return transfer::move(shape).bind(transfer::move(config), transfer::move(ports));
    if (!ports.secrets || !ports.http || config.generation_transport != GenerationTransport::http ||
        !config.headers.empty() || !option->is_object() || option->size() != 5)
        return {{RegistryCode::bind_refused}};
    for (auto field : {"environment", "service", "account", "header", "prefix"})
        if (!option->contains(field) || !(*option)[field].is_string())
            return {{RegistryCode::bind_refused}};
    AccessSpec access{
        (*option)["environment"].get<std::string>(),
        (*option)["header"].get<std::string>(),
        (*option)["prefix"].get<std::string>(),
        {(*option)["service"].get<std::string>(), (*option)["account"].get<std::string>()}};
    if (access.environment.empty() || access.environment.find('\0') != access.environment.npos ||
        access.ref.service.empty() || access.ref.account.empty() ||
        !((access.header == "Authorization" && access.prefix == "Bearer ") ||
          ((access.header == "x-api-key" || access.header == "x-goog-api-key") &&
           access.prefix.empty())))
        return {{RegistryCode::bind_refused}};
    config.model_options.erase(option);
    auto authorized = flux_foundry::make_lite_ptr<AuthorizedHttp>(std::exchange(ports.http, {}));
    IoPorts guarded{IoPort<HttpIo>(authorized), std::exchange(ports.websocket, {}),
                    std::exchange(ports.wire_storage, {}), ports.secrets};
    auto store = ports.secrets;
    auto binding = transfer::move(shape).bind(transfer::move(config), transfer::move(guarded));
    if (!binding || !binding.value)
        return binding;
    auto instance =
        Service::create<AccessService>(transfer::move(binding).value, transfer::move(store),
                                       transfer::move(authorized), transfer::move(access));
    if (!instance)
        return {{RegistryCode::capacity}};
    return {{}, OwnedService(instance, {destroy})};
}
}
