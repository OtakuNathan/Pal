#include "pal_native/loop_commands.hpp"
#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include "text_exchange.hpp"
#include "pal_native/interop/uv/handle.hpp"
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

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(Phase::validate_rulebook());
using E = Phase::Event;
struct Settle {
    std::string ticket;
    TextRunResult result;
};
struct Job {
    uv_loop_t* loop;
    port::Owner<PluginTextPort> port;
    std::optional<Settle> settlement;
};
struct Reply {
    using Value = std::variant<PluginTextRead, bool>;
    Value value;
    port::Owner<PluginTextPort> port;
};
// The worker owns only the language port and detached values, never the
// model binding or loop owner. Both calls return through the same FF join.
class Transfer final : public flux_foundry::fast_awaitable_base<Transfer, Reply, TextWorkFailure> {
    flux_foundry::inplace_t<Job> job_;
    flux_foundry::inplace_t<Reply::Value> reply_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<Transfer*>(request->data);
        // The port stays in the awaitable until the loop joins this work.
        auto* job = &self->job_.get();
        if (job->settlement) {
            auto* settlement = &*job->settlement;
            self->reply_.emplace(job->port->settle(std::exchange(settlement->ticket, {}),
                                                   std::exchange(settlement->result, {})));
        } else
            self->reply_.emplace(job->port->take());
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<Transfer*>(request->data);
        if (status || !self->reply_) {
            self->job_.destroy();
            return self->resume(async_result_type(flux_foundry::error_tag,
                                                  TextWorkFailure{status ? status : UV_EIO}));
        }
        auto port = std::exchange(self->job_.get().port, {});
        self->job_.destroy();
        self->resume(async_result_type(flux_foundry::value_tag,
                                       Reply{self->reply_.steal(), transfer::move(port)}));
    }

  public:
    using async_result_type = flux_foundry::result_t<Reply, TextWorkFailure>;
    explicit Transfer(flux_foundry::result_t<Job, TextWorkFailure> input) noexcept {
        if (input.has_value())
            job_.emplace(transfer::move(input).value());
    }
    bool available() const noexcept {
        return job_.has_value();
    }
    int submit() noexcept {
        uv_req_set_data(interop::uv_request(&work_), this);
        return uv_queue_work(job_.get().loop, &work_, work, joined);
    }
};
// The uv handle owns this allocation from successful attachment through
// uv_close. Only one read or settlement is in flight. A stopped poll is
// rearmed after the exact ticket has returned to the facet.
struct Exchange {
    uv_poll_t watch{};
    persistence::Descriptor descriptor;
    port::Owner<PluginTextPort> port;
    lease::access::exclusive_access<DialogueTextEffects> effects;
    std::vector<PluginTextGrant> grants;
    TextExchangeDone done;
    TextExchangeJoin receipt{TextExchangeCode::joined};
    Phase phase{};
    LoopCommands<Exchange> continuation{lease::access::make_rw(*this)};
    Exchange(persistence::Descriptor fd, port::Owner<PluginTextPort> language_port,
             lease::access::exclusive_access<DialogueTextEffects> target,
             std::vector<PluginTextGrant> authorized, TextExchangeDone complete) noexcept
        : descriptor(transfer::move(fd)), port(transfer::move(language_port)),
          effects(transfer::move(target)), grants(transfer::move(authorized)),
          done(transfer::move(complete)) {}
    struct Settlement {
        TextExchangeDone done;
        TextExchangeJoin result;
    };
    // Destroy the poll owner and release its effect lease before re-entering the caller.
    Settlement retire() noexcept {
        receipt.cleanup = descriptor.close();
        return {std::exchange(done, {}),
                std::exchange(receipt, TextExchangeJoin{TextExchangeCode::joined})};
    }
    void finish(TextExchangeCode code, int system) noexcept {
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
        uv_close(interop::uv_handle(&watch), [](uv_handle_t* handle) {
            auto settled =
                std::unique_ptr<Exchange>(static_cast<Exchange*>(handle->data))->retire();
            auto notify = std::exchange(settled.done, {});
            notify(transfer::move(settled).result);
        });
    }
    struct Receiver {
        using value_type = Transfer::async_result_type;
        LoopCommands<Exchange>::Route sink;
        void emplace(value_type reply) noexcept {
            if (!reply.has_value())
                return sink->call<&Exchange::finish>(TextExchangeCode::worker,
                                                     reply.error().system);
            sink->call<&Exchange::consume>(transfer::move(reply).value());
        }
    };
    void transfer(std::optional<Settle> settlement) noexcept {
        static const auto bp = flux_foundry::make_blueprint<Job, TextWorkFailure>() |
                               ff_static::await_inline<Transfer>() | flux_foundry::end();
        auto runner = flux_foundry::make_runner_view(bp, Receiver{continuation.port()});
        if (!runner(Job{watch.loop, std::exchange(port, {}), transfer::move(settlement)}))
            finish(TextExchangeCode::worker, UV_ENOMEM);
    }
    void settle(TextRunResult result) noexcept {
        if (!phase.dispatch<E::Reply>())
            return finish(TextExchangeCode::worker, UV_EPROTO);
        transfer(Settle{receipt.outstanding, transfer::move(result)});
    }
    void refuse(FaultKind kind, std::string reason) noexcept {
        if (!phase.dispatch<E::Refuse>())
            return finish(TextExchangeCode::worker, UV_EPROTO);
        transfer(
            Settle{receipt.outstanding, Fault{kind, Extent::not_applied, transfer::move(reason)}});
    }
    void consume(Reply reply) noexcept {
        lease::access::make_rw(port).assign(std::exchange(reply.port, {}));
        if (auto* sent = std::get_if<bool>(&reply.value)) {
            if (!*sent)
                return finish(TextExchangeCode::settle, 0);
            if (!phase.dispatch<E::Ack>())
                return finish(TextExchangeCode::worker, UV_EPROTO);
            receipt.outstanding.clear();
            ++receipt.settled;
            if (int rc = uv_poll_start(&watch, UV_READABLE, readable))
                finish(TextExchangeCode::watch, rc);
            return;
        }
        auto read = std::get<PluginTextRead>(transfer::move(reply).value);
        if (read.ticket.empty())
            return finish(TextExchangeCode::take, 0);
        receipt.outstanding.assign(read.ticket);
        if (!read.request)
            return refuse(FaultKind::schema, "invalid text request");
        auto grant = grants.cbegin();
        for (; grant != grants.cend(); ++grant)
            if (grant->purpose == read.request->purpose && grant->scope == read.request->scope &&
                grant->binding.endpoint == read.request->endpoint)
                break;
        if (grant == grants.end())
            return refuse(FaultKind::revoked, "text grant unavailable");
        auto work = bind_plugin_text(transfer::move(read), *grant);
        if (!work)
            return refuse(FaultKind::schema, "invalid text grant");
        if (!phase.dispatch<E::Admit>())
            return finish(TextExchangeCode::worker, UV_EPROTO);
        auto admitted =
            effects->isolated_text(std::exchange(work->first, {}), work->second,
                                   [target = continuation.port()](TextRunResult result) {
                                       target->call<&Exchange::settle>(transfer::move(result));
                                   });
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
            return owner->finish(TextExchangeCode::joined, 0);
        if (int rc = uv_poll_stop(handle))
            return owner->finish(TextExchangeCode::watch, rc);
        if (!owner->phase.dispatch<E::Read>())
            return owner->finish(TextExchangeCode::worker, UV_EPROTO);
        owner->transfer({});
    }
};
}
int attach_text_exchange(uv_loop_s* loop, int descriptor, port::Owner<PluginTextPort> port,
                         lease::access::exclusive_access<DialogueTextEffects> effects,
                         std::vector<PluginTextGrant> grants, TextExchangeDone done) noexcept {
    if (!loop || !port || descriptor < 0 || !done || grants.empty())
        return UV_EINVAL;
    for (auto item = grants.cbegin(); item != grants.cend(); ++item)
        if (item->scope.empty() || item->scope == "pal:resident" || item->purpose.empty() ||
            item->binding.endpoint.empty() || item->binding.digest.empty() ||
            !item->binding.generation || !item->binding.owner)
            return UV_EINVAL;
    persistence::Descriptor fd(posix::duplicate_cloexec(descriptor, 0));
    if (!fd.valid())
        return uv_translate_sys_error(errno);
    auto holder = storage::try_owner<Exchange>(transfer::move(fd), transfer::move(port),
                                               transfer::move(effects), transfer::move(grants),
                                               transfer::move(done));
    if (!holder)
        return UV_ENOMEM;
    if (int rc = uv_poll_init(loop, &holder->watch, holder->descriptor.get()))
        return rc;
    auto* owner = holder.release();
    uv_handle_set_data(interop::uv_handle(&owner->watch), owner);
    if (int rc = uv_poll_start(&owner->watch, UV_READABLE, Exchange::readable))
        owner->finish(TextExchangeCode::watch, rc);
    return 0;
}
}
