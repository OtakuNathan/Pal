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
l3::Outcome status(std::string root, std::string id,
                   l3::SwapControl action = l3::SwapControl::inspect, std::string timestamp = {}) {
    auto directory = persistence::Descriptor(
        ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!directory.valid())
        return l3::Fault{l3::Stage::catalogue, 0, errno};
    return l3::swap_status(std::move(root), std::move(directory),
                           {std::move(id), action, std::move(timestamp)});
}
bool observed_binding(memory::index_refresh::Binding expected) {
    auto observed =
        l3::providers(expected.root,
                      persistence::Descriptor(::open(
                          expected.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
    auto* binding = std::get_if<l3::ProviderSnapshot>(&observed);
    return binding && binding->provider == expected.provider &&
           binding->generation == expected.generation;
}
namespace ix = memory::index_refresh;
Receipt execute(Command command, std::unique_ptr<ix::Dispatch>& dispatch) noexcept {
    auto now = stamp();
    if (!now)
        return {{}, {}, UV_EIO};
    return std::visit(
        [&](auto value) -> Receipt {
            using T = decltype(value);
            if constexpr (std::is_same_v<T, ObserveReviewRegistry>) {
                Receipt receipt;
                receipt.declarations = observe_installed_review_registry(std::move(value.root));
                return receipt;
            } else if constexpr (std::is_same_v<T, BindReview>) {
                Receipt receipt;
                auto selected = std::move(value.selection);
                const bool bound = !selected.generation.empty();
                auto anchor = value.committed
                                  ? std::move(*value.committed)
                                  : memory::index_refresh::Binding{selected.root, selected.provider,
                                                                   selected.generation};
                if (anchor.root != selected.root || anchor.generation.empty() ||
                    (bound ? anchor.provider != selected.provider ||
                                 anchor.generation != selected.generation
                           : anchor.provider == selected.provider) ||
                    !value.facet || !observed_binding(anchor)) {
                    receipt.binding = ReviewBindingProof{ReviewBindingCode::refused,
                                                         {},
                                                         {},
                                                         {},
                                                         false,
                                                         "Native committed Memory binding changed"};
                    return receipt;
                }
                auto proof = value.facet->invoke();
                if (proof.code == ReviewBindingCode::complete &&
                    (proof.provider != selected.provider ||
                     proof.generation != selected.generation ||
                     proof.repository_generation != selected.generation || proof.ready != bound ||
                     !proof.diagnostic.empty() || !observed_binding(anchor)))
                    proof = {ReviewBindingCode::unconfirmed,
                             {},
                             {},
                             {},
                             false,
                             "Physical Memory binding observation differs from committed identity"};
                receipt.binding = std::move(proof);
                return receipt;
            } else if constexpr (std::is_same_v<T, CheckReview>) {
                Receipt receipt;
                if (observed_binding(value.committed))
                    receipt.catalogue_binding = std::move(value.committed);
                return receipt;
            } else if constexpr (std::is_same_v<T, Start>) {
                const bool automatic = bool(value.recovery);
                if (!automatic) {
                    auto before = status(value.root, value.id);
                    if (!std::holds_alternative<l3::SwapStatusSnapshot>(before))
                        return {{}, std::move(before), 0};
                }
                auto result = runner::start(value.root, value.id, *now, std::move(value.facet),
                                            !automatic, std::move(value.recovery));
                // Automatic recovery has no human presentation contract. Do
                // not reject an otherwise valid opaque/wide report just because
                // the human socket cannot represent its number lexemes.
                if (automatic)
                    return {std::move(result), {}};
                auto after = status(value.root, value.id);
                return {std::move(result), std::move(after)};
            } else if constexpr (std::is_same_v<T, Probe>) {
                return {{}, status(std::move(value.root), std::move(value.id))};
            } else if constexpr (std::is_same_v<T, Scan>) {
                Receipt receipt;
                receipt.recovered_fence = memory::fence::recover(value.root);
                auto const& fence = *receipt.recovered_fence;
                if (fence.stage != memory::fence::Stage::complete || fence.system || fence.sqlite ||
                    fence.cleanup || fence.guard == memory::fence::Extent::unknown ||
                    fence.catalogue == memory::fence::Extent::unknown)
                    return receipt;
                if (!value.committed || (!value.allow_index && value.generation_targets.empty()))
                    return receipt;
                receipt.scanned_jobs = true;
                if (value.committed->root != value.root) {
                    receipt.result.diagnostic = "Native recovery facet root binding changed";
                    return receipt;
                }
                channel::UserRouteOwner routes(value.root);
                auto route = routes.read();
                auto scope =
                    memory::swap::Json{{"provider", std::move(value.committed->provider)},
                                       {"generation", std::move(value.committed->generation)},
                                       {"allow_prepublication", !value.generation_targets.empty()},
                                       {"allow_index", value.allow_index},
                                       {"generation_targets", std::move(value.generation_targets)},
                                       {"notice_free", route.failure.ok() && !route.value}}
                        .dump();
                auto stored = memory::swap::run(
                    std::move(value.root),
                    static_cast<unsigned>(memory::swap::Operation::recovery_prepare),
                    std::move(scope), *now, 0, 0);
                receipt.result.code =
                    stored.stage == memory::swap::Stage::complete && stored.recovery
                        ? runner::Code::terminal
                        : runner::Code::refused;
                receipt.result.storage = std::move(stored);
                return receipt;
            } else if constexpr (std::is_same_v<T, Pause>) {
                auto observed = status(std::move(value.root), std::move(value.id),
                                       l3::SwapControl::pause, std::move(*now));
                return {{}, std::move(observed)};
            } else if constexpr (std::is_same_v<T, PrepareGeneration> ||
                                 std::is_same_v<T, AdmitGeneration>) {
                auto request = [&] {
                    if constexpr (std::is_same_v<T, AdmitGeneration>)
                        return std::move(value.request);
                    else
                        return std::move(value);
                }();
                Receipt receipt;
                const bool automatic = bool(request.recovery);
                if constexpr (std::is_same_v<T, AdmitGeneration>) {
                    if (automatic) {
                        channel::UserRouteOwner routes(request.root);
                        auto route = routes.read();
                        if (!route.failure.ok() || route.value) {
                            receipt.generation.emplace();
                            auto& refused = *receipt.generation;
                            refused.stage = memory::swap_generation::Stage::notice;
                            refused.diagnostic =
                                "Native cold migration now requires an actual sleep notice route";
                            refused.failure = memory::swap_runner::detail::transact(
                                request.root, memory::swap::Operation::recovery_failure,
                                {{"job_id", request.id},
                                 {"head", request.recovery->head},
                                 {"job_json", request.recovery->row},
                                 {"error", refused.diagnostic}},
                                *now);
                            return receipt;
                        }
                    }
                    receipt.generation = memory::swap_generation::admit(
                        request.root, request.id, std::move(request.facet), *now, request.resume,
                        {}, std::move(request.recovery), std::move(request.unavailable));
                    if (automatic && receipt.generation->admitted) {
                        // The physical describe can yield long enough for a new human
                        // route to appear. Recheck after the exact durable claim.
                        auto route = channel::UserRouteOwner(request.root).read();
                        if (!route.failure.ok() || route.value) {
                            auto result = std::move(*receipt.generation);
                            auto work = std::move(result.admitted->work);
                            result.admitted.reset();
                            receipt.generation = memory::swap_generation::detail::fail_claimed(
                                work, std::move(result), memory::swap_generation::Stage::notice,
                                "Native cold migration now requires an actual sleep notice route",
                                *now);
                            return receipt;
                        }
                        receipt.notice = NoticeAuthority::no_route;
                    }
                } else
                    receipt.generation = memory::swap_generation::prepare(
                        request.root, request.id, std::move(request.facet), *now, request.resume);
                if (!automatic && !receipt.generation->job.empty())
                    receipt.status = status(request.root, request.id);
                return receipt;
            } else if constexpr (std::is_same_v<T, CreateGeneration> ||
                                 std::is_same_v<T, AdmitNewGeneration>) {
                auto request = [&] {
                    if constexpr (std::is_same_v<T, AdmitNewGeneration>)
                        return std::move(value.request);
                    else
                        return std::move(value);
                }();
                Receipt receipt;
                if constexpr (std::is_same_v<T, AdmitNewGeneration>)
                    receipt.generation = memory::swap_generation::admit_create(
                        request.root, std::move(request.source), std::move(request.source_provider),
                        std::move(request.target_provider), std::move(request.facet), *now);
                else
                    receipt.generation = memory::swap_generation::create(
                        request.root, std::move(request.source), std::move(request.source_provider),
                        std::move(request.target_provider), std::move(request.facet), *now);
                if (auto job = memory::swap::detail::decode_job(receipt.generation->job))
                    receipt.status = status(request.root, job->id);
                return receipt;
            } else if constexpr (std::is_same_v<T, CopyGeneration>) {
                Receipt receipt;
                receipt.generation = memory::swap_generation::copy(std::move(value.work), *now);
                return receipt;
            } else if constexpr (std::is_same_v<T, AbortGeneration>) {
                Receipt receipt;
                receipt.generation = memory::swap_generation::detail::fail_claimed(
                    value.work, {}, memory::swap_generation::Stage::aborted,
                    std::move(value.diagnostic), *now);
                return receipt;
            } else if constexpr (std::is_same_v<T, InspectNoticeRoute>) {
                Receipt receipt;
                receipt.notice_route = channel::UserRouteOwner(std::move(value.root)).read();
                return receipt;
            } else if constexpr (std::is_same_v<T, memory::swap_generation::Reviewed>) {
                // Same-provider semantic maintenance has no backend-change notice.
                // The review must match the active source and its exact profile.
                Receipt receipt;
                receipt.generation =
                    memory::swap_generation::finish_reviewed(std::move(value), std::move(*now));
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
                        receipt.generation->diagnostic =
                            (value.authority == NoticeAuthority::no_route ||
                             value.authority == NoticeAuthority::cold_refused)
                                ? "Native cold migration now requires an actual sleep notice route"
                                : "Memory sleep notice requires an available external user route delivery";
                        receipt.generation->failure =
                            memory::swap_generation::detail::record_failure(
                                value.work, receipt.generation->diagnostic, *now);
                        return receipt;
                    }
                }
                receipt.generation =
                    memory::swap_generation::finish(std::move(value.work), std::move(*now));
                return receipt;
            } else if constexpr (std::is_same_v<T, Next>)
                return {runner::next(std::move(value.batch), std::move(*now), dispatch), {}};
            else
                return {runner::interrupt(std::move(value.batch), std::move(*now)), {}};
        },
        std::move(command));
}
struct Job {
    uv_loop_t* loop;
    Command command;
};
class Awaitable final : public flux_foundry::fast_awaitable_base<Awaitable, Receipt, WorkError> {
    std::optional<Job> job_;
    std::optional<Receipt> result_;
    uv_work_t work_{}, publish_{};
    std::unique_ptr<ix::Dispatch> dispatch_;
    std::unique_ptr<ix::Publication> effect_;
    std::optional<ix::Receipt> physical_;
    // The FF frame owns both uv requests until the final join. The HTTP
    // callback can only enqueue publication on that frame's owning loop.
    struct Resume final : ix::Reply {
        lease::access::exclusive_access<Awaitable> frame;
        explicit Resume(decltype(frame) value) : frame(std::move(value)) {}
        void publish(std::unique_ptr<ix::Publication> effect) noexcept override {
            frame->effect_ = std::move(effect);
            frame->queue_publication();
        }
        void finish(ix::Receipt receipt) noexcept override {
            frame->physical_ = std::move(receipt);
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
        auto batch = std::move(*self->result_->result.next);
        auto receipt = self->effect_ ? self->effect_->apply() : std::move(*self->physical_);
        self->effect_.reset();
        self->result_->result =
            runner::publish(std::move(batch), std::move(receipt), std::move(*now));
        OPENSSL_thread_stop();
    }
    void queue_publication() noexcept {
        publish_.data = this;
        auto code = uv_queue_work(job_->loop, &publish_, publish, joined);
        if (code)
            joined(&publish_, code);
    }
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        self->result_.emplace(execute(std::move(self->job_->command), self->dispatch_));
        // The actual physical provider may use Python SSL on the libuv
        // pool thread. Retire thread-local crypto state before the join.
        OPENSSL_thread_stop();
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        if (!status && self->dispatch_ && self->result_ && self->result_->result.next) {
            auto transport = std::move(self->dispatch_);
            return transport->start(*self->job_->loop,
                                    std::make_unique<Resume>(lease::access::make_rw(*self)));
        }
        self->job_.reset();
        if (!status && self->result_)
            self->resume(async_result_type(flux_foundry::value_tag, std::move(*self->result_)));
        else
            self->resume(
                async_result_type(flux_foundry::error_tag, WorkError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<Receipt, WorkError>;
    explicit Awaitable(flux_foundry::result_t<Job, WorkError>&& input) noexcept {
        if (input.has_value())
            job_.emplace(std::move(input.value()));
    }
    bool available() const noexcept {
        return bool(job_);
    }
    int submit() noexcept {
        work_.data = this;
        auto code = job_->loop ? uv_queue_work(job_->loop, &work_, work, joined) : UV_EINVAL;
        if (code) {
            job_.reset();
            resume(async_result_type(flux_foundry::error_tag, WorkError{code}));
        }
        return 0;
    }
};
struct Receiver {
    using value_type = Awaitable::async_result_type;
    Done* completion;
    void emplace(value_type&& value) noexcept {
        auto done = std::unique_ptr<Done>(completion);
        (*done)(value.has_value() ? std::move(value.value())
                                  : Receipt{{}, {}, value.error().system});
    }
};
}
Enqueue submit(uv_loop_s& loop, Command command, Done done) noexcept {
    if (!done)
        return Enqueue::invalid;
    static constexpr auto blueprint = flux_foundry::make_blueprint<Job, WorkError>() |
                                      ff_static::await_inline<Awaitable>() | flux_foundry::end();
    auto completion = std::unique_ptr<Done>(new (std::nothrow) Done(std::move(done)));
    if (!completion)
        return Enqueue::full;
    auto runner = flux_foundry::make_runner_view(blueprint, Receiver{completion.get()});
    auto* transferred = completion.release();
    if (!runner(Job{&loop, std::move(command)})) {
        delete transferred;
        return Enqueue::full;
    }
    return Enqueue::queued;
}
}
