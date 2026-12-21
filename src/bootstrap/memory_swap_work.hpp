#pragma once
#include "review_provider.hpp"
#include "installed_review_registry.hpp"
#include "../channel/user_route.hpp"
#include "../history/memory_swap_index_runner.hpp"
#include "../history/memory_swap_generation_runner.hpp"
#include "../history/memory_swap_status_reader.hpp"
#include "pal_native/resident.hpp"
#include <functional>
#include <variant>

struct uv_loop_s;
namespace pal::native_v1::bootstrap {
namespace swap_work {
struct ObserveReviewRegistry {
    std::string root;
};
struct BindReview {
    ReviewProviderSelection selection;
    std::unique_ptr<ReviewBindingOperation> facet;
    std::optional<memory::index_refresh::Binding> committed{};
};
struct CheckReview {
    memory::index_refresh::Binding committed;
};
struct Start {
    std::string root, id;
    std::unique_ptr<memory::index_refresh::Operation> facet;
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
    std::unique_ptr<memory::swap_facet::Operation> facet;
    bool resume = true;
    std::optional<memory::swap::RecoverySelection> recovery{};
    std::string unavailable{};
};
struct CreateGeneration {
    std::string root, source, source_provider, target_provider;
    std::unique_ptr<memory::swap_facet::Operation> facet;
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
    std::optional<memory::l3_inventory::Outcome> status;
    int work_error = 0;
    std::optional<memory::swap_generation::Result> generation{};
    std::optional<NoticeAuthority> notice{};
    std::optional<memory::fence::Receipt> recovered_fence{};
    std::optional<ReviewBindingProof> binding{};
    std::optional<memory::index_refresh::Binding> catalogue_binding{};
    bool scanned_jobs = false;
    std::optional<channel::UserRouteReceipt> notice_route{};
    std::optional<ReviewDeclarations> declarations{};
};
using Done = std::function<void(Receipt)>;
// One FF/libuv work receipt. The owning caller keeps the exact job slot
// until this receipt joins, then decides whether to dispatch another
// batch, pause or retire. Never runs a second resident event loop.
Enqueue submit(uv_loop_s&, Command, Done) noexcept;
}
}
