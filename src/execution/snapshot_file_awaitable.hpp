#pragma once
#include "pal_native/interop/uv/handle.hpp"
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/transfer.hpp"
#include "snapshot_orphan_io.hpp"
#include "snapshot_stream_io.hpp"
#include "snapshot_handoff.hpp"
#if __has_include(<flux_foundry/flow/flow.h>)
#include <flux_foundry/flow/flow.h>
#else
#include <flow/flow.h>
#endif
#include <uv.h>
#include <openssl/crypto.h>
#include <variant>

namespace pal::native_v1::execution::snapshots::files {
struct AppendJob {
    Writer writer;
    std::string bytes;
};
struct AppendStreamsJob {
    Writer writer;
    std::vector<StreamRange> streams;
};
struct FinishJob {
    Writer writer;
};
struct AbortJob {
    Writer writer;
};
struct RemoveJob {
    std::string root;
    Ref ref;
};
struct RemoveBatch {
    std::string root;
    std::vector<Claim> claims;
};
struct RemovalTicket {
    ClaimNumber ticket;
    std::string id;
    friend auto operator<=>(RemovalTicket, RemovalTicket) = default;
};
struct RemovalResult {
    RemovalTicket ticket;
    bool attempted = false;
    Failure failure{};
};
struct SweepJob {
    std::string root;
    Ids retained;
};
struct PreviewJob {
    std::string root;
    Ref ref;
    std::uint64_t budget;
};
using Operation =
    std::variant<OpenRequest, AppendJob, AppendStreamsJob, FinishJob, AbortJob, RemoveJob,
                 RemoveBatch, SweepJob, PreviewJob, AdoptBatch, RetractBatch>;
struct Job {
    // The owning FF lane retains its uv_loop_t until all jobs join. Only
    // libuv's required OS handle is borrowed; the business payload is owned.
    uv_loop_t* loop = nullptr;
    Operation operation;
};
enum class WorkExtent { not_submitted, completed, cancelled };
struct Completion {
    WorkExtent extent;
    int backend_status = 0;
    Failure failure{};
    Writer writer{};
    std::optional<Ref> reference{};
    std::vector<RemovalResult> removals{};
    std::optional<SweepEffect> sweep{};
    std::optional<PreviewChunks> preview{};
    std::optional<RetractBatch> adopted{};
};
inline Completion refused(Operation operation, WorkExtent extent, int status) noexcept {
    return std::visit(
        [extent, status](auto op) -> Completion {
            using T = std::decay_t<decltype(op)>;
            Completion result{extent, status};
            if constexpr (std::is_same_v<T, AppendJob> || std::is_same_v<T, AppendStreamsJob> ||
                          std::is_same_v<T, FinishJob> || std::is_same_v<T, AbortJob>)
                return {extent, status, {}, transfer::move(op).writer};
            else if constexpr (std::is_same_v<T, RemoveBatch>) {
                result.removals.reserve(op.claims.size());
                for (auto claim : transfer::Drain{transfer::move(op).claims}) {
                    auto ticket = claim.ticket;
                    result.removals.push_back({{ticket, transfer::move(claim).ref.id}});
                }
            }
            return result;
        },
        transfer::move(operation));
}
inline Completion perform(Operation operation) {
    return std::visit(
        [](auto op) -> Completion {
            using T = std::decay_t<decltype(op)>;
            if constexpr (std::is_same_v<T, OpenRequest>) {
                if (op.identity.empty()) {
                    auto identity = fresh_identity();
                    if (!identity.failure.ok())
                        return {WorkExtent::completed, 0, identity.failure};
                    op.identity.assign(transfer::move(identity).value);
                }
                auto opened = OpenWriter::open(transfer::move(op));
                return {WorkExtent::completed, 0, opened.failure, transfer::move(opened).value};
            } else if constexpr (std::is_same_v<T, AppendJob>) {
                auto appended =
                    OpenWriter::append(std::exchange(op.writer, {}), std::exchange(op.bytes, {}));
                return {WorkExtent::completed, 0, appended.failure, transfer::move(appended).value};
            } else if constexpr (std::is_same_v<T, AppendStreamsJob>) {
                auto appended =
                    append_streams(std::exchange(op.writer, {}), std::exchange(op.streams, {}));
                return {WorkExtent::completed, 0, appended.failure, transfer::move(appended).value};
            } else if constexpr (std::is_same_v<T, FinishJob>) {
                auto finished = OpenWriter::finish(transfer::move(op).writer);
                if (!finished.failure.ok())
                    return {WorkExtent::completed, 0, finished.failure};
                return {WorkExtent::completed, 0, {}, {}, transfer::move(finished).value};
            } else if constexpr (std::is_same_v<T, AbortJob>) {
                return {WorkExtent::completed, 0, OpenWriter::abort(transfer::move(op).writer)};
            } else if constexpr (std::is_same_v<T, AdoptBatch>) {
                auto result = adopt_files(transfer::move(op));
                Completion out{WorkExtent::completed, 0, result.failure};
                if (result.failure.ok())
                    out.adopted.emplace(transfer::move(result).value);
                return out;
            } else if constexpr (std::is_same_v<T, RetractBatch>) {
                return {WorkExtent::completed, 0, retract_files(transfer::move(op))};
            } else if constexpr (std::is_same_v<T, RemoveJob>) {
                return {WorkExtent::completed, 0,
                        remove_snapshot(std::exchange(op.root, {}), std::exchange(op.ref, {}))};
            } else if constexpr (std::is_same_v<T, RemoveBatch>) {
                Completion out{WorkExtent::completed};
                out.removals.reserve(op.claims.size());
                auto root = std::exchange(op.root, {});
                for (auto claim : transfer::Drain{transfer::move(op).claims}) {
                    auto ticket = claim.ticket;
                    auto id = claim.ref.id;
                    auto failure = remove_snapshot(root, transfer::move(claim).ref);
                    out.removals.push_back({{ticket, transfer::move(id)}, true, failure});
                }
                return out;
            } else if constexpr (std::is_same_v<T, SweepJob>) {
                Completion out{WorkExtent::completed};
                out.sweep.emplace(
                    sweep_orphans(std::exchange(op.root, {}), std::exchange(op.retained, {})));
                return out;
            } else {
                auto preview = preview_snapshot(std::exchange(op.root, {}),
                                                std::exchange(op.ref, {}), op.budget);
                Completion out{WorkExtent::completed, 0, preview.failure};
                if (preview.failure.ok())
                    out.preview.emplace(transfer::move(preview).value);
                return out;
            }
        },
        transfer::move(operation));
}
struct FlowFailure {
    enum class Kind { allocation, admission, cancelled };
    Kind kind;
    int detail = 0;
};
enum class ReapCode {
    ok,
    full,
    closed,
    ledger_refused,
    submission_refused,
    cancelled,
    flow_failure,
    invariant,
    file_failure
};
struct PreviewRequest {
    Ref ref;
    std::uint64_t budget;
};
struct PreviewReply {
    ReapCode code;
    Code authority = Code::ok;
    WorkExtent extent = WorkExtent::not_submitted;
    int backend_status = 0;
    std::optional<FlowFailure::Kind> flow_failure{};
    Failure failure{};
    std::optional<PreviewChunks> value{};
    bool needs_reap = false;
};
struct SweepReply {
    ReapCode code;
    Code authority = Code::ok;
    WorkExtent extent = WorkExtent::not_submitted;
    int backend_status = 0;
    std::optional<FlowFailure::Kind> flow_failure{};
    SweepEffect evidence{};
};
struct ReapReply {
    ReapCode code;
    Code authority = Code::ok;
    WorkExtent extent = WorkExtent::not_submitted;
    int backend_status = 0;
    std::optional<FlowFailure::Kind> flow_failure{};
    std::vector<RemovalResult> removals{};
};

}
namespace flux_foundry {
template <>
struct awaitable_creating_error<pal::native_v1::execution::snapshots::files::FlowFailure> {
    static auto make() noexcept {
        using E = pal::native_v1::execution::snapshots::files::FlowFailure;
        return E{E::Kind::allocation};
    }
};
template <> struct cancel_error<pal::native_v1::execution::snapshots::files::FlowFailure> {
    static auto make(cancel_kind kind) noexcept {
        using E = pal::native_v1::execution::snapshots::files::FlowFailure;
        return E{E::Kind::cancelled, static_cast<int>(kind)};
    }
};
template <>
struct async_submission_failed_error<pal::native_v1::execution::snapshots::files::FlowFailure> {
    static auto make(int detail) noexcept {
        using E = pal::native_v1::execution::snapshots::files::FlowFailure;
        return E{E::Kind::admission, detail};
    }
};
}
namespace pal::native_v1::execution::snapshots::files {
// One physical file effect per FF suspension. The worker gets its exclusive
// owned payload, not the ledger or a lease. libuv rejoins on the same owner
// loop; exactly one terminal resume returns all surviving values.
class FileAwaitable final
    : public flux_foundry::fast_awaitable_base<FileAwaitable, Completion, FlowFailure> {
    Job job_;
    uv_work_t work_{};
    std::optional<Completion> result_;
    // libuv retains its process-wide worker pool beyond an individual FF
    // lane and even beyond dynamic image teardown. Release OpenSSL's
    // thread-local RNG/error/provider resources on the actual worker before
    // returning it to the pool. This does not free the owning Writer's
    // explicit EVP context or the process-wide OpenSSL library.
    struct CryptoThreadScope {
        CryptoThreadScope() noexcept = default;
        CryptoThreadScope(CryptoThreadScope const&) = delete;
        ~CryptoThreadScope() noexcept {
            OPENSSL_thread_stop();
        }
    };
    static void work(uv_work_t* request) noexcept {
        CryptoThreadScope crypto;
        auto* self = static_cast<FileAwaitable*>(request->data);
        self->result_.emplace(perform(std::exchange(self->job_.operation, {})));
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<FileAwaitable*>(request->data);
        if (self->result_) {
            self->result_->backend_status = status;
            self->resume(async_result_type(flux_foundry::value_tag,
                                           std::exchange(self->result_, {}).value()));
            return;
        }
        self->resume(async_result_type(
            flux_foundry::value_tag,
            refused(std::exchange(self->job_.operation, {}), WorkExtent::cancelled, status)));
    }

  public:
    using async_result_type = flux_foundry::result_t<Completion, FlowFailure>;
    explicit FileAwaitable(flux_foundry::result_t<Job, FlowFailure> input) noexcept
        : job_(input.has_value() ? transfer::move(input).value() : Job{}) {}
    bool available() const noexcept {
        return true;
    }
    int submit() noexcept {
        uv_req_set_data(interop::uv_request(&work_), this);
        int status = job_.loop ? uv_queue_work(job_.loop, &work_, work, joined) : UV_EINVAL;
        if (status) {
            // Submission refusal transfers the writer back unchanged; no later
            // callback is allowed on this path.
            resume(async_result_type(
                flux_foundry::value_tag,
                refused(std::exchange(job_.operation, {}), WorkExtent::not_submitted, status)));
        }
        return 0;
    }
};
}
