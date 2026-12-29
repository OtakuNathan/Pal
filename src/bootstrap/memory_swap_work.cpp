#include "pal_native/bind_once.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "memory_swap_work.hpp"
#include "../channel/user_route.hpp"
#include "pal_native/static_flow.hpp"
#include <ctime>
#include <openssl/crypto.h>
#include <uv.h>
#include <lease/lease.hpp>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native memory swap work requires explicit outcomes
#endif
namespace pal::native_v1::bootstrap::swap_work {
int Endpoint::post(uv_work_s* request, void (*work)(uv_work_s*),
                   void (*joined)(uv_work_s*, int)) const noexcept {
    return loop_ ? uv_queue_work(loop_, request, work, joined) : UV_EINVAL;
}
void Endpoint::start(port::Owner<memory::index_refresh::Dispatch> transport,
                     port::Owner<memory::index_refresh::Reply> reply) const noexcept {
    transport->start(loop_, transfer::move(reply));
}
struct WorkError {
    int system;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::bootstrap::swap_work::WorkError> {
    static auto make() noexcept {
        return pal::native_v1::bootstrap::swap_work::WorkError{UV_ENOMEM};
    }
};
template <> struct async_submission_failed_error<pal::native_v1::bootstrap::swap_work::WorkError> {
    static auto make(int code) noexcept {
        return pal::native_v1::bootstrap::swap_work::WorkError{code};
    }
};
template <> struct cancel_error<pal::native_v1::bootstrap::swap_work::WorkError> {
    static auto make(cancel_kind) noexcept {
        return pal::native_v1::bootstrap::swap_work::WorkError{UV_ECANCELED};
    }
};
}
namespace pal::native_v1::bootstrap::swap_work {
namespace {
namespace l3 = memory::l3_inventory;
namespace runner = memory::swap_runner;
std::optional<std::string> stamp() noexcept {
    auto now = std::time(nullptr);
    std::tm time{};
    char buffer[40]{};
    if (now == std::time_t(-1) || !gmtime_r(&now, &time) ||
        !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S+00:00", &time))
        return {};
    return std::string(buffer);
}
l3::Outcome status(std::string root, std::string id, l3::SwapControl action,
                   std::string timestamp) {
    auto directory = persistence::Descriptor(::pal::native_v1::posix::open_file(
        root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!directory.valid())
        return l3::Fault{l3::Stage::catalogue, 0, errno};
    return l3::swap_status(transfer::move(root), transfer::move(directory),
                           {transfer::move(id), action, transfer::move(timestamp)});
}
l3::Outcome status(std::string root, std::string id) {
    return status(transfer::move(root), transfer::move(id), l3::SwapControl::inspect, {});
}
bool observed_binding(memory::index_refresh::Binding expected) {
    auto observed =
        l3::providers(expected.root,
                      persistence::Descriptor(::pal::native_v1::posix::open_file(
                          expected.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
    auto* binding = std::get_if<l3::ProviderSnapshot>(&observed);
    return binding && binding->provider == expected.provider &&
           binding->generation == expected.generation;
}
namespace ix = memory::index_refresh;
Receipt execute(Command command, port::Owner<ix::Dispatch>* dispatch) noexcept {
    auto now = stamp();
    if (!now)
        return {{}, {}, UV_EIO};
    return std::visit(
        ff_static::bind_once(
            [dispatch](auto now, auto value) -> Receipt {
                using T = decltype(value);
                if constexpr (std::is_same_v<T, ObserveReviewRegistry>) {
                    Receipt receipt;
                    receipt.declarations.emplace(
                        observe_installed_review_registry(std::exchange(value.root, {})));
                    return receipt;
                } else if constexpr (std::is_same_v<T, BindReview>) {
                    Receipt receipt;
                    auto selected = std::exchange(value.selection, {});
                    const bool bound = !selected.generation.empty();
                    auto anchor = value.committed
                                      ? *std::exchange(value.committed, {})
                                      : memory::index_refresh::Binding{
                                            selected.root, selected.provider, selected.generation};
                    if (anchor.root != selected.root || anchor.generation.empty() ||
                        (bound ? anchor.provider != selected.provider ||
                                     anchor.generation != selected.generation
                               : anchor.provider == selected.provider) ||
                        !value.facet || !observed_binding(anchor)) {
                        receipt.binding.emplace(
                            ReviewBindingProof{ReviewBindingCode::refused,
                                               {},
                                               {},
                                               {},
                                               false,
                                               "Native committed Memory binding changed"});
                        return receipt;
                    }
                    auto proof = value.facet->invoke();
                    if (proof.code == ReviewBindingCode::complete &&
                        (proof.provider != selected.provider ||
                         proof.generation != selected.generation ||
                         proof.repository_generation != selected.generation ||
                         proof.ready != bound || !proof.diagnostic.empty() ||
                         !observed_binding(anchor)))
                        receipt.binding.emplace(ReviewBindingProof{
                            ReviewBindingCode::unconfirmed,
                            {},
                            {},
                            {},
                            false,
                            "Physical Memory binding observation differs from committed identity"});
                    else
                        receipt.binding.emplace(transfer::move(proof));
                    return receipt;
                } else if constexpr (std::is_same_v<T, CheckReview>) {
                    Receipt receipt;
                    if (observed_binding(value.committed))
                        receipt.catalogue_binding.emplace(transfer::move(value).committed);
                    return receipt;
                } else if constexpr (std::is_same_v<T, Start>) {
                    const bool automatic = bool(value.recovery);
                    if (!automatic) {
                        auto before = status(value.root, value.id);
                        if (!std::holds_alternative<l3::SwapStatusSnapshot>(before))
                            return {{}, transfer::move(before), 0};
                    }
                    auto result =
                        runner::start(value.root, value.id, *now, std::exchange(value.facet, {}),
                                      !automatic, std::exchange(value.recovery, {}));
                    // Automatic recovery has no human presentation contract. Do
                    // not reject an otherwise valid opaque/wide report just because
                    // the human socket cannot represent its number lexemes.
                    if (automatic)
                        return {transfer::move(result), {}};
                    auto after = status(value.root, value.id);
                    return {transfer::move(result), transfer::move(after)};
                } else if constexpr (std::is_same_v<T, Probe>) {
                    return {{}, status(std::exchange(value.root, {}), std::exchange(value.id, {}))};
                } else if constexpr (std::is_same_v<T, Scan>) {
                    Receipt receipt;
                    receipt.recovered_fence.emplace(memory::fence::recover(value.root));
                    auto const* fence = &*receipt.recovered_fence;
                    if (fence->stage != memory::fence::Stage::complete || fence->system ||
                        fence->sqlite || fence->cleanup ||
                        fence->guard == memory::fence::Extent::unknown ||
                        fence->catalogue == memory::fence::Extent::unknown)
                        return receipt;
                    if (!value.committed ||
                        (!value.allow_index && value.generation_targets.empty()))
                        return receipt;
                    receipt.scanned_jobs = true;
                    if (value.committed->root != value.root) {
                        receipt.result.diagnostic.assign(
                            "Native recovery facet root binding changed");
                        return receipt;
                    }
                    channel::UserRouteOwner routes(value.root);
                    auto route = routes.read();
                    auto scope =
                        memory::swap::Json{
                            {"provider", std::exchange(value.committed->provider, {})},
                            {"generation", std::exchange(value.committed->generation, {})},
                            {"allow_prepublication", !value.generation_targets.empty()},
                            {"allow_index", value.allow_index},
                            {"generation_targets", std::exchange(value.generation_targets, {})},
                            {"notice_free", route.failure.ok() && !route.value}}
                            .dump();
                    auto stored = memory::swap::run(
                        std::exchange(value.root, {}),
                        static_cast<unsigned>(memory::swap::Operation::recovery_prepare),
                        transfer::move(scope), *now, 0, 0);
                    auto code = stored.stage == memory::swap::Stage::complete && stored.recovery
                                    ? runner::Code::terminal
                                    : runner::Code::refused;
                    return {.result = {.code = code, .storage = transfer::move(stored)},
                            .recovered_fence = transfer::move(receipt).recovered_fence,
                            .scanned_jobs = true};
                } else if constexpr (std::is_same_v<T, Pause>) {
                    auto observed =
                        status(std::exchange(value.root, {}), std::exchange(value.id, {}),
                               l3::SwapControl::pause, std::exchange(*now, {}));
                    return {{}, transfer::move(observed)};
                } else if constexpr (std::is_same_v<T, PrepareGeneration> ||
                                     std::is_same_v<T, AdmitGeneration>) {
                    auto request = [](T input) {
                        if constexpr (std::is_same_v<T, AdmitGeneration>)
                            return transfer::move(input).request;
                        else
                            return input;
                    }(transfer::move(value));
                    Receipt receipt;
                    const bool automatic = bool(request.recovery);
                    if constexpr (std::is_same_v<T, AdmitGeneration>) {
                        if (automatic) {
                            channel::UserRouteOwner routes(request.root);
                            auto route = routes.read();
                            if (!route.failure.ok() || route.value) {
                                receipt.generation.emplace();
                                auto* refused = &*receipt.generation;
                                refused->stage = memory::swap_generation::Stage::notice;
                                refused->diagnostic.assign(
                                    "Native cold migration now requires an actual sleep notice route");
                                refused->failure.emplace(memory::swap_runner::detail::transact(
                                    request.root, memory::swap::Operation::recovery_failure,
                                    {{"job_id", request.id},
                                     {"head", request.recovery->head},
                                     {"job_json", request.recovery->row},
                                     {"error", refused->diagnostic}},
                                    *now));
                                return receipt;
                            }
                        }
                        receipt.generation.emplace(memory::swap_generation::admit(
                            request.root, request.id, std::exchange(request.facet, {}), *now,
                            request.resume, {}, std::exchange(request.recovery, {}),
                            std::exchange(request.unavailable, {})));
                        if (automatic && receipt.generation->admitted) {
                            // The physical describe can yield long enough for a new human
                            // route to appear. Recheck after the exact durable claim.
                            auto route = channel::UserRouteOwner(request.root).read();
                            if (!route.failure.ok() || route.value) {
                                auto result = *std::exchange(receipt.generation, {});
                                auto work = std::exchange(result.admitted->work, {});
                                result.admitted.reset();
                                receipt.generation.emplace(
                                    memory::swap_generation::detail::fail_claimed(
                                        transfer::move(work), transfer::move(result),
                                        memory::swap_generation::Stage::notice,
                                        "Native cold migration now requires an actual sleep notice route",
                                        *now));
                                return receipt;
                            }
                            receipt.notice.emplace(NoticeAuthority::no_route);
                        }
                    } else
                        receipt.generation.emplace(memory::swap_generation::prepare(
                            request.root, request.id, std::exchange(request.facet, {}), *now,
                            request.resume));
                    if (!automatic && !receipt.generation->job.empty())
                        receipt.status.emplace(status(request.root, request.id));
                    return receipt;
                } else if constexpr (std::is_same_v<T, CreateGeneration> ||
                                     std::is_same_v<T, AdmitNewGeneration>) {
                    auto request = [](T input) {
                        if constexpr (std::is_same_v<T, AdmitNewGeneration>)
                            return transfer::move(input).request;
                        else
                            return input;
                    }(transfer::move(value));
                    Receipt receipt;
                    if constexpr (std::is_same_v<T, AdmitNewGeneration>)
                        receipt.generation.emplace(memory::swap_generation::admit_create(
                            request.root, std::exchange(request.source, {}),
                            std::exchange(request.source_provider, {}),
                            std::exchange(request.target_provider, {}),
                            std::exchange(request.facet, {}), *now));
                    else
                        receipt.generation.emplace(memory::swap_generation::create(
                            request.root, std::exchange(request.source, {}),
                            std::exchange(request.source_provider, {}),
                            std::exchange(request.target_provider, {}),
                            std::exchange(request.facet, {}), *now));
                    if (auto job = memory::swap::detail::decode_job(receipt.generation->job))
                        receipt.status.emplace(status(request.root, job->id));
                    return receipt;
                } else if constexpr (std::is_same_v<T, CopyGeneration>) {
                    Receipt receipt;
                    receipt.generation.emplace(
                        memory::swap_generation::copy(std::exchange(value.work, {}), *now, {}, {}));
                    return receipt;
                } else if constexpr (std::is_same_v<T, AbortGeneration>) {
                    Receipt receipt;
                    receipt.generation.emplace(memory::swap_generation::detail::fail_claimed(
                        std::exchange(value.work, {}), {}, memory::swap_generation::Stage::aborted,
                        std::exchange(value.diagnostic, {}), *now));
                    return receipt;
                } else if constexpr (std::is_same_v<T, InspectNoticeRoute>) {
                    Receipt receipt;
                    receipt.notice_route.emplace(
                        channel::UserRouteOwner(std::exchange(value.root, {})).read());
                    return receipt;
                } else if constexpr (std::is_same_v<T, memory::swap_generation::Reviewed>) {
                    // Same-provider semantic maintenance has no backend-change notice.
                    // The review must match the active source and its exact profile.
                    Receipt receipt;
                    receipt.generation.emplace(memory::swap_generation::finish_reviewed(
                        transfer::move(value), std::exchange(*now, {})));
                    return receipt;
                } else if constexpr (std::is_same_v<T, FinishGeneration>) {
                    Receipt receipt;
                    {
                        // The observed persisted route alone has no delivery authority.
                        // An external proof must match the route whose physical receipt
                        // joined under this lease, immediately before freeze.
                        channel::UserRouteOwner routes(value.work.root);
                        auto route = routes.read();
                        const bool authorized =
                            route.failure.ok() &&
                            ((value.authority == NoticeAuthority::no_route && !route.value) ||
                             (value.authority == NoticeAuthority::operator_delivered &&
                              (!route.value || route.value->channel == "socket")) ||
                             (value.authority == NoticeAuthority::external_delivered &&
                              value.external && route.value == value.external &&
                              value.external->channel != "socket"));
                        if (!authorized) {
                            receipt.generation.emplace();
                            receipt.generation->stage = memory::swap_generation::Stage::notice;
                            receipt.generation->diagnostic.assign(
                                (value.authority == NoticeAuthority::no_route ||
                                 value.authority == NoticeAuthority::cold_refused)
                                    ? "Native cold migration now requires an actual sleep notice route"
                                    : "Memory sleep notice requires an available external user route delivery");
                            receipt.generation->failure.emplace(
                                memory::swap_generation::detail::record_failure(
                                    &value.work, receipt.generation->diagnostic, *now, false));
                            return receipt;
                        }
                    }
                    receipt.generation.emplace(memory::swap_generation::finish(
                        std::exchange(value.work, {}), std::exchange(*now, {})));
                    return receipt;
                } else if constexpr (std::is_same_v<T, Next>)
                    return {runner::next(std::exchange(value.batch, {}), std::exchange(*now, {}),
                                         dispatch),
                            {}};
                else
                    return {
                        runner::interrupt(std::exchange(value.batch, {}), std::exchange(*now, {})),
                        {}};
            },
            transfer::move(now)),
        transfer::move(command));
}
struct Job {
    Port port;
    Command command;
};
class Awaitable final : public flux_foundry::fast_awaitable_base<Awaitable, Receipt, WorkError> {
    std::optional<Job> job_;
    std::optional<Receipt> result_;
    uv_work_t work_{}, publish_{};
    port::Owner<ix::Dispatch> dispatch_;
    std::optional<ix::Delivery> delivery_;
    // The FF frame owns both uv requests until the final join. The HTTP
    // callback can only enqueue publication on that frame's owning loop.
    struct Resume final {
        lease::access::exclusive_access<Awaitable> frame;
        explicit Resume(decltype(frame) value) : frame(transfer::move(value)) {}
        void finish(ix::Delivery delivery) noexcept {
            frame->delivery_.emplace(transfer::move(delivery));
            frame->queue_publication();
        }
    };
    static void publish(uv_work_t* request) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        auto now = stamp();
        if (!now) {
            self->result_.reset();
            return;
        }
        auto batch = *std::exchange(self->result_->result.next, {});
        auto receipt = ix::settle(*std::exchange(self->delivery_, {}));
        self->result_.emplace(Receipt{
            runner::publish(transfer::move(batch), transfer::move(receipt), *transfer::move(now)),
            {}});
        OPENSSL_thread_stop();
    }
    void queue_publication() noexcept {
        uv_req_set_data(interop::uv_request(&publish_), this);
        auto code = job_->port->post(&publish_, publish, joined);
        if (code)
            joined(&publish_, code);
    }
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        self->result_.emplace(execute(std::exchange(self->job_->command, {}), &self->dispatch_));
        // The actual physical provider may use Python SSL on the libuv
        // pool thread. Retire thread-local crypto state before the join.
        OPENSSL_thread_stop();
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        if (!status && self->dispatch_ && self->result_ && self->result_->result.next) {
            auto transport = std::exchange(self->dispatch_, {});
            auto reply = port::create<ix::Reply, Resume>(lease::access::make_rw(*self));
            if (!reply)
                return joined(request, UV_ENOMEM);
            return self->job_->port->start(transfer::move(transport), transfer::move(reply));
        }
        self->job_.reset();
        if (!status && self->result_)
            self->resume(
                async_result_type(flux_foundry::value_tag, *std::exchange(self->result_, {})));
        else
            self->resume(
                async_result_type(flux_foundry::error_tag, WorkError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<Receipt, WorkError>;
    explicit Awaitable(flux_foundry::result_t<Job, WorkError> input) noexcept {
        if (input.has_value())
            job_.emplace(transfer::move(input).value());
    }
    bool available() const noexcept {
        return bool(job_);
    }
    int submit() noexcept {
        uv_req_set_data(interop::uv_request(&work_), this);
        auto code = job_->port->post(&work_, work, joined);
        if (code) {
            job_.reset();
            resume(async_result_type(flux_foundry::error_tag, WorkError{code}));
        }
        return 0;
    }
};
struct Receiver {
    using value_type = Awaitable::async_result_type;
    Port port;
    std::uint64_t ticket;
    void emplace(value_type value) noexcept {
        auto completion = port->take(ticket);
        completion(value.has_value() ? transfer::move(value).value()
                                     : Receipt{{}, {}, value.error().system});
    }
};
}
Enqueue submit(Port port, Command command, Done done) noexcept {
    if (!done)
        return Enqueue::invalid;
    static const auto blueprint = flux_foundry::make_blueprint<Job, WorkError>() |
                                  ff_static::await_inline<Awaitable>() | flux_foundry::end();
    auto ticket = port->reserve(transfer::move(done));
    if (!ticket)
        return Enqueue::full;
    auto runner = flux_foundry::make_runner_view(blueprint, Receiver{port, ticket});
    if (!runner(Job{port, transfer::move(command)})) {
        (void)port->take(ticket);
        return Enqueue::full;
    }
    return Enqueue::queued;
}
}
