#include "text_exchange.hpp"
#include "../persistence/io.hpp"
#include "pal_native/static_flow.hpp"
#include <fcntl.h>
#include <sys/socket.h>
#include <uv.h>
#define SM_DEF "text_exchange_phase.inc"
#include "jacquard/machine.hpp"

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin text exchange requires explicit outcomes
#endif

namespace pal::native_v1::bootstrap {
struct TextWorkFailure {
    int system;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::bootstrap::TextWorkFailure> {
    static auto make() noexcept {
        return pal::native_v1::bootstrap::TextWorkFailure{UV_ENOMEM};
    }
};
template <> struct async_submission_failed_error<pal::native_v1::bootstrap::TextWorkFailure> {
    static auto make(int code) noexcept {
        return pal::native_v1::bootstrap::TextWorkFailure{code};
    }
};
template <> struct cancel_error<pal::native_v1::bootstrap::TextWorkFailure> {
    static auto make(cancel_kind) noexcept {
        return pal::native_v1::bootstrap::TextWorkFailure{UV_ECANCELED};
    }
};
}
namespace pal::native_v1::bootstrap {
namespace {
struct Phase final : jacquard::TextExchangePhase::Machine<Phase> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Phase::validate_rulebook());
using E = Phase::Event;
struct Settle {
    std::string ticket;
    TextRunResult result;
};
struct Job {
    uv_loop_t* loop;
    std::unique_ptr<PluginTextPort> port;
    std::optional<Settle> settlement;
};
struct Reply {
    std::unique_ptr<PluginTextPort> port;
    std::variant<PluginTextRead, bool> value;
};
// The worker owns only the language port and detached values, never the
// model binding or loop owner. Both calls return through the same FF join.
class Transfer final : public flux_foundry::fast_awaitable_base<Transfer, Reply, TextWorkFailure> {
    std::optional<Job> job_;
    std::optional<Reply> reply_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<Transfer*>(request->data);
        auto job = std::move(*self->job_);
        if (job.settlement) {
            auto sent = job.port->settle(std::move(job.settlement->ticket),
                                         std::move(job.settlement->result));
            self->reply_.emplace(Reply{std::move(job.port), sent});
        } else {
            auto read = job.port->take();
            self->reply_.emplace(Reply{std::move(job.port), std::move(read)});
        }
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<Transfer*>(request->data);
        self->job_.reset();
        if (status || !self->reply_)
            return self->resume(async_result_type(flux_foundry::error_tag,
                                                  TextWorkFailure{status ? status : UV_EIO}));
        self->resume(async_result_type(flux_foundry::value_tag, std::move(*self->reply_)));
    }

  public:
    using async_result_type = flux_foundry::result_t<Reply, TextWorkFailure>;
    explicit Transfer(flux_foundry::result_t<Job, TextWorkFailure>&& input) noexcept {
        if (input.has_value())
            job_.emplace(std::move(input.value()));
    }
    bool available() const noexcept {
        return job_.has_value();
    }
    int submit() noexcept {
        work_.data = this;
        return uv_queue_work(job_->loop, &work_, work, joined);
    }
};
// The uv handle owns this allocation from successful attachment through
// uv_close. Only one read or settlement is in flight. A stopped poll is
// rearmed after the exact ticket has returned to the facet.
struct Exchange {
    mutable uv_poll_t watch{};
    persistence::Descriptor descriptor;
    mutable std::unique_ptr<PluginTextPort> port;
    mutable lease::access::exclusive_access<DialogueTextEffects> effects;
    std::vector<PluginTextGrant> grants;
    TextExchangeDone done;
    mutable TextExchangeJoin receipt{TextExchangeCode::joined};
    mutable Phase phase{};
    lease::access::shared_access<Exchange const> continuation =
        lease::access::make_ro(std::as_const(*this));
    void finish(TextExchangeCode code, int system = 0) const noexcept {
        if (!(code == TextExchangeCode::joined ? phase.dispatch<E::End>()
                                               : phase.dispatch<E::Fail>())) {
            code = TextExchangeCode::worker;
            system = UV_EPROTO;
        }
        // Failure to take or settle must also wake the other end. Closing
        // only our duplicate cannot signal EOF while Python owns the original.
        if (code != TextExchangeCode::joined && ::shutdown(descriptor.get(), SHUT_RDWR) != 0)
            receipt.disconnect = errno;
        receipt.code = code;
        receipt.system = system;
        uv_close(reinterpret_cast<uv_handle_t*>(&watch), [](uv_handle_t* handle) {
            auto owner = std::unique_ptr<Exchange>(static_cast<Exchange*>(handle->data));
            auto done = std::move(owner->done);
            auto result = std::move(owner->receipt);
            result.cleanup = owner->descriptor.close();
            owner.reset();
            done(std::move(result));
        });
    }
    struct Receiver {
        using value_type = Transfer::async_result_type;
        lease::access::shared_access<Exchange const> sink;
        void emplace(value_type&& reply) noexcept {
            if (!reply.has_value())
                return sink->finish(TextExchangeCode::worker, reply.error().system);
            sink->consume(std::move(reply.value()));
        }
    };
    void transfer(std::optional<Settle> settlement = {}) const noexcept {
        static constexpr auto bp = flux_foundry::make_blueprint<Job, TextWorkFailure>() |
                                   ff_static::await_inline<Transfer>() | flux_foundry::end();
        auto runner = flux_foundry::make_runner_view(bp, Receiver{continuation});
        if (!runner(Job{watch.loop, std::move(port), std::move(settlement)}))
            finish(TextExchangeCode::worker, UV_ENOMEM);
    }
    void settle(TextRunResult result) const noexcept {
        if (!phase.dispatch<E::Reply>())
            return finish(TextExchangeCode::worker, UV_EPROTO);
        transfer(Settle{receipt.outstanding, std::move(result)});
    }
    void refuse(FaultKind kind, std::string reason) const noexcept {
        if (!phase.dispatch<E::Refuse>())
            return finish(TextExchangeCode::worker, UV_EPROTO);
        transfer(Settle{receipt.outstanding, Fault{kind, Extent::not_applied, std::move(reason)}});
    }
    void consume(Reply reply) const noexcept {
        port = std::move(reply.port);
        if (auto* sent = std::get_if<bool>(&reply.value)) {
            if (!*sent)
                return finish(TextExchangeCode::settle);
            if (!phase.dispatch<E::Ack>())
                return finish(TextExchangeCode::worker, UV_EPROTO);
            receipt.outstanding.clear();
            ++receipt.settled;
            if (int rc = uv_poll_start(&watch, UV_READABLE, readable))
                finish(TextExchangeCode::watch, rc);
            return;
        }
        auto read = std::get<PluginTextRead>(std::move(reply.value));
        if (read.ticket.empty())
            return finish(TextExchangeCode::take);
        receipt.outstanding = read.ticket;
        if (!read.request)
            return refuse(FaultKind::schema, "invalid text request");
        auto grant = std::find_if(grants.begin(), grants.end(), [&](auto const& item) {
            return item.purpose == read.request->purpose && item.scope == read.request->scope &&
                   item.binding.endpoint == read.request->endpoint;
        });
        if (grant == grants.end())
            return refuse(FaultKind::revoked, "text grant unavailable");
        auto work = bind_plugin_text(std::move(read), *grant);
        if (!work)
            return refuse(FaultKind::schema, "invalid text grant");
        if (!phase.dispatch<E::Admit>())
            return finish(TextExchangeCode::worker, UV_EPROTO);
        auto admitted = effects->isolated_text(
            std::move(work->first), work->second,
            [target = continuation](TextRunResult result) { target->settle(std::move(result)); });
        if (admitted != Enqueue::queued)
            settle(Fault{FaultKind::unavailable, Extent::not_applied,
                         "text admission refused " + std::to_string(static_cast<int>(admitted))});
    }
    static void readable(uv_poll_t* handle, int status, int events) noexcept {
        auto* owner = static_cast<Exchange*>(handle->data);
        if (status || !(events & UV_READABLE))
            return owner->finish(TextExchangeCode::watch, status ? status : UV_EIO);
        char signal;
        ssize_t size;
        do {
            size = ::recv(owner->descriptor.get(), &signal, 1, MSG_PEEK | MSG_DONTWAIT);
        } while (size < 0 && errno == EINTR);
        if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        if (size < 0)
            return owner->finish(TextExchangeCode::watch, uv_translate_sys_error(errno));
        if (!size)
            return owner->finish(TextExchangeCode::joined);
        if (int rc = uv_poll_stop(handle))
            return owner->finish(TextExchangeCode::watch, rc);
        if (!owner->phase.dispatch<E::Read>())
            return owner->finish(TextExchangeCode::worker, UV_EPROTO);
        owner->transfer();
    }
};
}
int attach_text_exchange(uv_loop_s& loop, int descriptor, std::unique_ptr<PluginTextPort> port,
                         lease::access::exclusive_access<DialogueTextEffects> effects,
                         std::vector<PluginTextGrant> grants, TextExchangeDone done) noexcept {
    if (!port || descriptor < 0 || !done || grants.empty())
        return UV_EINVAL;
    for (auto const& item : grants)
        if (item.scope.empty() || item.scope == "pal:resident" || item.purpose.empty() ||
            item.binding.endpoint.empty() || item.binding.digest.empty() ||
            !item.binding.generation || !item.binding.owner)
            return UV_EINVAL;
    persistence::Descriptor fd(::fcntl(descriptor, F_DUPFD_CLOEXEC, 0));
    if (!fd.valid())
        return uv_translate_sys_error(errno);
    auto holder = std::unique_ptr<Exchange>(new (std::nothrow) Exchange{{},
                                                                        std::move(fd),
                                                                        std::move(port),
                                                                        std::move(effects),
                                                                        std::move(grants),
                                                                        std::move(done)});
    if (!holder)
        return UV_ENOMEM;
    if (int rc = uv_poll_init(&loop, &holder->watch, holder->descriptor.get()))
        return rc;
    auto* owner = holder.release();
    owner->watch.data = owner;
    if (int rc = uv_poll_start(&owner->watch, UV_READABLE, Exchange::readable))
        owner->finish(TextExchangeCode::watch, rc);
    return 0;
}
}
