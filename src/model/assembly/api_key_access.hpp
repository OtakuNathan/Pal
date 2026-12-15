#pragma once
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
template <class Machine> struct Rules {
    template <typename Machine::State F, typename Machine::Event E, typename Machine::State T>
    constexpr bool operator()(typename Machine::template trans_t<F, E, T>,
                              Machine&) const noexcept {
        return true;
    }
};
// Separate generated machines for physical secret settlement and publication.
struct ReadMachine final : jacquard::ApiKeyReadPhase::Machine<ReadMachine> {
    using Hooks =
        jacquard::overload<Rules<ReadMachine>, jacquard::allow_all, jacquard::ignore_illegal>;
};
struct BindingMachine final : jacquard::ApiKeyBindingPhase::Machine<BindingMachine> {
    using Hooks =
        jacquard::overload<Rules<BindingMachine>, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(ReadMachine::validate_rulebook());
static_assert(BindingMachine::validate_rulebook());

inline Failure refused(std::string diagnostic, FailureKind kind = FailureKind::unavailable) {
    return shapes::failure(kind, Extent::not_submitted, std::move(diagnostic));
}
inline Failure missing_key() {
    auto value = refused("native API key unavailable or invalid");
    value.access = AccessFailureEvidence{"api_key_ref", "credential_unavailable"};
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
inline constexpr auto flow =
    flux_foundry::make_blueprint<portal::invocation<R>, portal::async_error>() |
    ff_static::await_inline<portal::ff::invocation_awaitable<portal::invocation<R>>>() |
    flux_foundry::end();
template <class R, class Handler> struct InlineReceiver {
    using value_type = flux_foundry::result_t<R, portal::async_error>;
    Handler handler;
    void emplace(value_type&& value) noexcept {
        handler(std::move(value));
    }
};
template <class R, class Handler> void invoke(portal::invocation<R> operation, Handler handler) {
    static_assert(std::is_nothrow_copy_constructible_v<Handler>,
                  "API key continuation must carry only the context and completion token");
    auto runner = flux_foundry::make_fast_runner_view(
        flow<R>, InlineReceiver<R, Handler>{std::move(handler)});
    runner(std::move(operation));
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
                security::SecretIo& store) {
        if (phase_.state() == State::Acquiring) {
            if (result.has_value()) {
                auto reply = std::move(result.value());
                if (auto* acquired = std::get_if<security::SecretAcquired>(&reply)) {
                    id_ = acquired->id;
                    key_.value = std::move(acquired->value);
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
            auto ignored = store.abandon_unsubmitted(id_);
            if (ignored)
                outcome = refused("native API key release unresolved");
        } else {
            auto reply = std::move(result.value());
            if (auto* released = std::get_if<security::SecretReleased>(&reply);
                released && released->id.value == id_.value)
                outcome = std::move(key_.value);
            else if (auto* failed = std::get_if<security::StoreFailure>(&reply))
                outcome = store_refused(*failed);
            else
                outcome = refused("invalid API key release receipt", FailureKind::protocol);
        }
        id_ = {};
        advance<Event::Settled>();
        return outcome;
    }
};

// Model-owned authorization decorator, below the immutable shape service
// but above the resident's dumb transport. Shape validation happens at
// mount, before the old published generation can be replaced. The only
// runtime operation here is adding an already authorized typed header.
class AuthorizedHttp final : public HttpIo {
    std::shared_ptr<HttpIo> lower_;
    std::optional<http::Header> header_;

  public:
    explicit AuthorizedHttp(std::shared_ptr<HttpIo> lower) : lower_(std::move(lower)) {}
    ~AuthorizedHttp() {
        if (header_ && !header_->value.empty())
            OPENSSL_cleanse(header_->value.data(), header_->value.size());
    }
    bool publish(http::Header value) {
        if (header_)
            return false;
        header_.emplace(std::move(value));
        return true;
    }
    http::Admission submit(http::Request request) noexcept override {
        if (!header_)
            return http::Failure{http::FailureKind::unavailable,
                                 http::SubmissionExtent::not_connected};
        for (auto const& header : request.headers) {
            if (header.name.size() != header_->name.size())
                continue;
            bool match = true;
            for (std::size_t i = 0; i < header.name.size(); ++i) {
                auto lower = [](unsigned char c) {
                    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
                };
                if (lower(header.name[i]) != lower(header_->name[i])) {
                    match = false;
                    break;
                }
            }
            if (match)
                return http::Failure{http::FailureKind::invalid_request,
                                     http::SubmissionExtent::not_connected};
        }
        request.headers.push_back(*header_);
        return lower_->submit(std::move(request));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept override {
        return lower_->next(id, std::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept override {
        return lower_->cancel(id);
    }
};

// All first callers wait for a single credential resolution. The validated
// shape never sees key material, and cannot submit until its model image
// releases the secret transaction and publishes the immutable auth header.
class AccessService final : public Service {
    struct Context : std::enable_shared_from_this<Context> {
        using State = BindingMachine::State;
        using Event = BindingMachine::Event;
        using Ready = std::function<void(std::optional<Failure>)>;
        BindingMachine phase;
        std::shared_ptr<security::SecretIo> secrets;
        std::shared_ptr<AuthorizedHttp> authorized;
        AccessSpec access;
        OwnedService inner;
        std::deque<Ready> waiting;
        std::optional<ReadRun> read_run;
        std::size_t forwarding = 0;
        template <Event E> void advance() noexcept {
            if (!phase.template dispatch<E>())
                std::terminate();
        }
        Context(OwnedService service, std::shared_ptr<security::SecretIo> store,
                std::shared_ptr<AuthorizedHttp> carrier, AccessSpec spec)
            : secrets(std::move(store)), authorized(std::move(carrier)), access(std::move(spec)),
              inner(std::move(service)) {}
        void publish(KeyResult outcome) {
            std::optional<Failure> failure;
            if (auto* error = std::get_if<Failure>(&outcome))
                failure = std::move(*error);
            else {
                security::fernet::Cleansed key(std::move(std::get<std::string>(outcome)));
                if (key.value.empty() || key.value.find_first_of("\r\n") != key.value.npos ||
                    key.value.find('\0') != key.value.npos)
                    failure = missing_key();
                else {
                    if (authorized->publish({access.header, access.prefix + key.value}))
                        advance<Event::Publish>();
                    else {
                        failure =
                            refused("native API key publication refused", FailureKind::protocol);
                        advance<Event::Refuse>();
                    }
                }
            }
            if (phase.state() == State::Resolving)
                advance<Event::ResolveFailed>();
            auto pending = std::move(waiting);
            waiting.clear();
            for (auto& callback : pending)
                callback(failure);
        }
        void issue_key(security::SecretCommand value) {
            invoke(secrets->exchange(std::move(value)),
                   [self = shared_from_this()](auto result) noexcept {
                       if (!self->read_run)
                           std::terminate();
                       auto step = self->read_run->joined(std::move(result), *self->secrets);
                       if (auto* release = std::get_if<security::ReleaseSecret>(&step))
                           self->issue_key(*release);
                       else {
                           self->read_run.reset();
                           self->publish(std::get<KeyResult>(std::move(step)));
                       }
                   });
        }
        void ready(Ready callback) {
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
            waiting.push_back(std::move(callback));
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
            issue_key(security::AcquireSecret{access.ref, 20000});
        }
        bool drained() const noexcept {
            return phase.state() != State::Resolving && !read_run && waiting.empty() &&
                   forwarding == 0 && (!inner || inner->quiescent());
        }
    };
    std::shared_ptr<Context> context_;
    template <class R, class A>
    portal::invocation<R> route(A command, portal::invocation<R> (Service::*method)(A)) {
        return portal::erase_invocation(portal::make_invocation<R>(
            context_,
            [command = std::move(command), method](Context& ctx, auto done) mutable noexcept {
                // A never-authorized service has no transport/cache carrier to retire.
                if constexpr (std::is_same_v<A, DeactivateTransport> ||
                              std::is_same_v<A, RetireCacheTurn>) {
                    if (ctx.phase.state() != BindingMachine::State::Bound) {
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
                    if (ctx.phase.state() != BindingMachine::State::Bound) {
                        done.finish(portal::async_result<R>(
                            R(refused("native API key service has no admitted operation",
                                      FailureKind::invalid_request))));
                        return portal::async_submission::accept();
                    }
                }
                ctx.ready([owner = ctx.shared_from_this(), command = std::move(command), method,
                           done = std::move(done)](std::optional<Failure> error) mutable {
                    if (error) {
                        done.finish(portal::async_result<R>(R(std::move(*error))));
                        return;
                    }
                    ++owner->forwarding;
                    invoke(((*owner->inner).*method)(std::move(command)),
                           [owner, done = std::move(done)](auto value) mutable noexcept {
                               --owner->forwarding;
                               if (value.has_value())
                                   done.finish(portal::async_result<R>(std::move(value.value())));
                               else
                                   done.finish(portal::async_result<R>(R(shapes::failure(
                                       FailureKind::unavailable, Extent::unknown,
                                       "native API key shape invocation refused"))));
                           });
                });
                return portal::async_submission::accept();
            }));
    }

  public:
    AccessService(OwnedService service, std::shared_ptr<security::SecretIo> secrets,
                  std::shared_ptr<AuthorizedHttp> carrier, AccessSpec access)
        : context_(std::make_shared<Context>(std::move(service), std::move(secrets),
                                             std::move(carrier), std::move(access))) {}
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    portal::invocation<Result> Name(Argument command) override {                                   \
        return route(std::move(command), &Service::Name);                                          \
    }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
    bool quiescent() const noexcept override {
        return context_->drained();
    }
};
inline void destroy(Service* service) noexcept {
    delete service;
}
inline ServiceBinding bind(EndpointConfig config, IoPorts ports,
                           std::unique_ptr<ShapeFactory> shape) noexcept {
    auto option = config.model_options.find("api_key_access");
    if (option == config.model_options.end())
        return shape->bind(std::move(config), std::move(ports));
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
    auto authorized = std::make_shared<AuthorizedHttp>(std::move(ports.http));
    ports.http = authorized;
    auto store = ports.secrets;
    auto binding = shape->bind(std::move(config), std::move(ports));
    if (!binding || !binding.value)
        return binding;
    return {{},
            OwnedService(new AccessService(std::move(binding.value), std::move(store),
                                           std::move(authorized), std::move(access)),
                         {destroy})};
}
}
