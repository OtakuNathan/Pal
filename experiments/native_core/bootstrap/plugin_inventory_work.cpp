#include "package_removal_flow.hpp"
#include "package_activation.hpp"
#include "package_publication.hpp"
#include "plugin_inventory_work.hpp"
#include "package_job_work.hpp"
#include "pal_native/static_flow.hpp"
#include <uv.h>
#include <openssl/crypto.h>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin inventory work requires explicit outcomes
#endif
namespace pal::native_v1::bootstrap::plugin_inventory_work {
struct WorkError {
    int system;
};
}
namespace flux_foundry {
template <>
struct awaitable_creating_error<pal::native_v1::bootstrap::plugin_inventory_work::WorkError> {
    static auto make() noexcept {
        return pal::native_v1::bootstrap::plugin_inventory_work::WorkError{UV_ENOMEM};
    }
};
template <>
struct async_submission_failed_error<pal::native_v1::bootstrap::plugin_inventory_work::WorkError> {
    static auto make(int code) noexcept {
        return pal::native_v1::bootstrap::plugin_inventory_work::WorkError{code};
    }
};
template <> struct cancel_error<pal::native_v1::bootstrap::plugin_inventory_work::WorkError> {
    static auto make(cancel_kind) noexcept {
        return pal::native_v1::bootstrap::plugin_inventory_work::WorkError{UV_ECANCELED};
    }
};
}
namespace pal::native_v1::bootstrap::plugin_inventory_work {
namespace {
struct Inventory {
    using Result = InstalledRegistryObservation;
    std::string root;
    Result apply() {
        return observe_installed_plugin_registry(std::move(root));
    }
};
struct ReadJobs {
    using Result = config::packages::Outcome;
    std::string root;
    config::packages::Jobs query;
    std::optional<std::string> active;
    Result apply() {
        return config::packages::inspect(std::move(root), std::move(query), std::move(active));
    }
};
struct Persist {
    using Result = config::packages::job::Stored;
    std::string root;
    config::packages::job::Write request;
    Result apply() {
        return config::packages::job::persist(std::move(root), std::move(request));
    }
};
template <class Work> struct Job {
    lease::access::exclusive_access<uv_loop_t> loop;
    Work work;
};
template <class Work>
class Awaitable final
    : public flux_foundry::fast_awaitable_base<Awaitable<Work>, typename Work::Result, WorkError> {
    std::optional<Job<Work>> job_;
    std::optional<Work> input_;
    std::optional<typename Work::Result> result_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        self->result_.emplace(self->input_->apply());
        // libuv pool threads may outlive process-wide OpenSSL teardown.
        OPENSSL_thread_stop();
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        self->input_.reset();
        if (!status && self->result_)
            self->resume(async_result_type(flux_foundry::value_tag, std::move(*self->result_)));
        else
            self->resume(
                async_result_type(flux_foundry::error_tag, WorkError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<typename Work::Result, WorkError>;
    explicit Awaitable(flux_foundry::result_t<Job<Work>, WorkError>&& input) noexcept {
        if (input.has_value())
            job_.emplace(std::move(input.value()));
    }
    bool available() const noexcept {
        return bool(job_);
    }
    int submit() noexcept {
        input_.emplace(std::move(job_->work));
        work_.data = this;
        // The C API borrows the loop only for submission. Release the
        // exclusive access before FF can deliver a synchronous refusal.
        auto code = uv_queue_work(job_->loop.operator->().operator->(), &work_, work, joined);
        job_.reset();
        if (code) {
            input_.reset();
            this->resume(async_result_type(flux_foundry::error_tag, WorkError{code}));
        }
        return 0;
    }
};
template <class Work> struct Receiver {
    using value_type = typename Awaitable<Work>::async_result_type;
    Port<typename Work::Result> port;
    void emplace(value_type&& result) noexcept {
        if (result.has_value())
            port->post(std::move(result.value()));
        else
            port->post(result.error().system);
    }
};
template <class Work>
Enqueue run(Job<Work> job, Port<typename Work::Result> port,
            std::function<void(std::variant<typename Work::Result, int>)> done) noexcept {
    if (!port->reserve(std::move(done)))
        return Enqueue::full;
    static constexpr auto blueprint = flux_foundry::make_blueprint<Job<Work>, WorkError>() |
                                      ff_static::await_inline<Awaitable<Work>>() |
                                      flux_foundry::end();
    auto runner = flux_foundry::make_runner_view(blueprint, Receiver<Work>{port});
    if (runner(std::move(job)))
        return Enqueue::queued;
    port->refuse();
    return Enqueue::full;
}
}
Enqueue submit(uv_loop_s& loop, Port<InstalledRegistryObservation> port, std::string root,
               Done done) noexcept {
    if (!done || root.empty())
        return Enqueue::invalid;
    return run<Inventory>(
        {lease::access::make_rw(loop), {std::move(root)}}, std::move(port),
        [done = std::move(done)](std::variant<InstalledRegistryObservation, int> result) {
            if (auto* error = std::get_if<int>(&result))
                done(InstalledLanguageFailure{InstalledLanguageStage::work, 0, *error});
            else
                done(std::get<InstalledRegistryObservation>(std::move(result)));
        });
}
Enqueue submit_prepare(uv_loop_s& loop, Port<packages::Preparation> port, PrepareWork work,
                       PrepareDone done) noexcept {
    if (!done || work.root.empty() || work.distribution.python.empty() ||
        work.distribution.source_root.empty())
        return Enqueue::invalid;
    return run<PrepareWork>(
        {lease::access::make_rw(loop), std::move(work)}, std::move(port),
        [done = std::move(done)](std::variant<packages::Preparation, int> result) {
            if (auto* error = std::get_if<int>(&result))
                done(packages::Failure{"package preparation submission failed", *error});
            else
                done(std::get<packages::Preparation>(std::move(result)));
        });
}
Enqueue submit_read(uv_loop_s& loop, Port<packages::Outcome> port, std::string root,
                    packages::Jobs query, std::optional<std::string> active,
                    ReadDone done) noexcept {
    if (!done || root.empty())
        return Enqueue::invalid;
    return run<ReadJobs>(
        {lease::access::make_rw(loop), {std::move(root), std::move(query), std::move(active)}},
        std::move(port), [done = std::move(done)](std::variant<packages::Outcome, int> result) {
            if (auto* error = std::get_if<int>(&result))
                done(packages::Failure{"package observation submission failed", *error});
            else
                done(std::get<packages::Outcome>(std::move(result)));
        });
}
Enqueue submit_write(uv_loop_s& loop, Port<config::packages::job::Stored> port, std::string root,
                     config::packages::job::Write request, WriteDone done) noexcept {
    namespace job = config::packages::job;
    if (!done || root.empty())
        return Enqueue::invalid;
    auto id = request.id;
    auto revision = request.revision;
    return run<Persist>(
        {lease::access::make_rw(loop), {std::move(root), std::move(request)}}, std::move(port),
        [id = std::move(id), revision,
         done = std::move(done)](std::variant<job::Stored, int> result) {
            if (auto* error = std::get_if<int>(&result))
                done(job::Stored{
                    id, revision, job::Publication::absent,
                    config::packages::Failure{"package persistence submission failed", *error}});
            else
                done(std::get<job::Stored>(std::move(result)));
        });
}
}
namespace pal::native_v1::bootstrap::package_publication {
Enqueue submit(uv_loop_s& loop, lane::Port<Work::Result> port, Work work,
               std::function<void(Joined)> done) noexcept {
    if (!done)
        return Enqueue::invalid;
    return lane::run<Work>({lease::access::make_rw(loop), std::move(work)}, std::move(port),
                           std::move(done));
}
}
namespace pal::native_v1::bootstrap::package_activation {
Enqueue submit(uv_loop_s& loop, lane::Port<Scan::Result> port, Scan scan, Scanned done) {
    if (!done || scan.root.empty())
        return Enqueue::invalid;
    return lane::run<Scan>({lease::access::make_rw(loop), std::move(scan)}, std::move(port),
                           [done = std::move(done)](std::variant<Scan::Result, int> reply) {
                               if (auto* error = std::get_if<int>(&reply))
                                   return done(
                                       pkg::Failure{"Package scan worker unavailable", *error});
                               done(std::get<Scan::Result>(std::move(reply)));
                           });
}
}
namespace pal::native_v1::bootstrap::package_removal {
Enqueue submit(uv_loop_s& loop, lane::Port<Work::Result> port, Work work,
               std::function<void(Joined)> done) noexcept {
    if (!done)
        return Enqueue::invalid;
    return lane::run<Work>({lease::access::make_rw(loop), std::move(work)}, std::move(port),
                           std::move(done));
}
}
