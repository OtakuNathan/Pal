#pragma once
#include "../include/pal_native/transfer.hpp"
#include "review_provider.hpp"
#include "loop_callbacks.hpp"
#include "installed_review_registry.hpp"
#include "../channel/user_route.hpp"
#include "../history/memory_swap_index_runner.hpp"
#include "../history/memory_swap_generation_runner.hpp"
#include "../history/memory_swap_status_reader.hpp"
#include "pal_native/resident.hpp"
#include <functional>
#include <variant>

struct uv_loop_s;
struct uv_work_s;
namespace pal::native_v1::bootstrap {
namespace swap_work {
struct ObserveReviewRegistry {
    std::string root;
};
struct BindReview {
    ReviewProviderSelection selection;
    port::Owner<ReviewBindingOperation> facet;
    std::optional<memory::index_refresh::Binding> committed{};
};
struct CheckReview {
    memory::index_refresh::Binding committed;
};
struct Start {
    std::string root, id;
    port::Owner<memory::index_refresh::Operation> facet;
    std::optional<memory::swap::RecoverySelection> recovery{};
};
struct Probe {
    std::string root, id;
};
struct Scan {
    std::string root;
    std::optional<memory::index_refresh::Binding> committed;
    bool allow_index = false;
    std::vector<std::string> generation_targets{};
};
struct Next {
    memory::swap_runner::Batch batch;
};
struct Interrupt {
    memory::swap_runner::Batch batch;
};
struct Pause {
    std::string root, id;
};
struct PrepareGeneration {
    std::string root, id;
    port::Owner<memory::swap_facet::Operation> facet;
    bool resume = true;
    std::optional<memory::swap::RecoverySelection> recovery{};
    std::string unavailable{};
};
struct CreateGeneration {
    std::string root, source, source_provider, target_provider;
    port::Owner<memory::swap_facet::Operation> facet;
};
struct AdmitGeneration {
    PrepareGeneration request;
};
struct AdmitNewGeneration {
    CreateGeneration request;
};
struct CopyGeneration {
    memory::swap_generation::Admitted work;
};
struct AbortGeneration {
    memory::swap_generation::Prepared work;
    std::string diagnostic;
};
struct InspectNoticeRoute {
    std::string root;
};
enum class NoticeAuthority {
    operator_delivered,
    no_route,
    external_delivered,
    refused,
    cold_refused
};
struct FinishGeneration {
    memory::swap_generation::Prepared work;
    NoticeAuthority authority;
    std::optional<channel::UserRoute> external{};
};
using Command =
    std::variant<ObserveReviewRegistry, BindReview, CheckReview, Start, Next, Interrupt, Pause,
                 Probe, Scan, PrepareGeneration, CreateGeneration, AdmitGeneration,
                 AdmitNewGeneration, CopyGeneration, AbortGeneration, InspectNoticeRoute,
                 FinishGeneration, memory::swap_generation::Reviewed>;
struct Receipt {
    memory::swap_runner::Result result;
    std::optional<memory::l3_inventory::Outcome> status{};
    int work_error = 0;
    std::optional<memory::swap_generation::Result> generation{};
    std::optional<NoticeAuthority> notice{};
    std::optional<memory::fence::Receipt> recovered_fence{};
    std::optional<ReviewBindingProof> binding{};
    std::optional<memory::index_refresh::Binding> catalogue_binding{};
    bool scanned_jobs = false;
    std::optional<channel::UserRouteReceipt> notice_route{};
    std::optional<ReviewDeclarations> declarations{};
    memory::l3_inventory::SwapWorkerFault failure(std::string fallback) const;
};
using Done = std::function<void(Receipt)>;
// A copied receiver has a lease on the submission endpoint. Callback
// ownership and ticket issuance stay in the enclosing, immovable lane.
class Endpoint final {
    uv_loop_s* const loop_;
    LoopCallbacks<Done>* const callbacks_;
    friend class Lane;
    explicit Endpoint(uv_loop_s* loop, LoopCallbacks<Done>* callbacks) noexcept
        : loop_(loop), callbacks_(callbacks) {}

  public:
    Endpoint(Endpoint const&) = delete;
    std::uint64_t reserve(Done done) const noexcept {
        return callbacks_->reserve(transfer::move(done));
    }
    Done take(std::uint64_t ticket) const noexcept {
        return callbacks_->take(ticket);
    }
    int post(uv_work_s* request, void (*work)(uv_work_s*),
             void (*joined)(uv_work_s*, int)) const noexcept;
    void start(port::Owner<memory::index_refresh::Dispatch> transport,
               port::Owner<memory::index_refresh::Reply> reply) const noexcept;
};
using Port = lease::access::shared_access<Endpoint const>;
class Lane final {
    LoopCallbacks<Done> callbacks_;
    Endpoint const endpoint_;
    Port port_ = lease::access::make_ro(endpoint_);

  public:
    explicit Lane(uv_loop_s* loop) : endpoint_(loop, &callbacks_) {}
    Port port() const noexcept {
        return port_;
    }
};
// One FF/libuv work receipt. The owning caller keeps the exact job slot
// until this receipt joins, then decides whether to dispatch another
// batch, pause or retire. Never runs a second resident event loop.
Enqueue submit(Port, Command, Done) noexcept;
}
}
