#include "../include/pal_native/transfer.hpp"
#include <base/traits.h>
#include <flow/flow_def.h>
#include <system_error>

#if !FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
namespace flux_foundry {
template <> struct cancel_error<std::error_code> {
    static auto make(cancel_kind) noexcept {
        return std::make_error_code(std::errc::operation_canceled);
    }
};
template <> struct awaitable_creating_error<std::error_code> {
    static auto make() noexcept {
        return std::make_error_code(std::errc::not_enough_memory);
    }
};
template <> struct async_submission_failed_error<std::error_code> {
    static auto make() noexcept {
        return std::make_error_code(std::errc::resource_unavailable_try_again);
    }
    static auto make(int) noexcept {
        return make();
    }
};
template <> struct async_any_failed_error<std::error_code> {
    static auto make(size_t) noexcept {
        return std::make_error_code(std::errc::io_error);
    }
};
template <> struct async_all_failed_error<std::error_code> {
    static auto make() noexcept {
        return std::make_error_code(std::errc::io_error);
    }
};
}
#endif
#include "tool_execution_port.hpp"
#include "pal_native/static_flow.hpp"
namespace pal::native_v1::bootstrap {
namespace {
namespace ff = flux_foundry;
using E = ff::flow_async_agg_err_t;
struct Call final : ff::awaitable_base<Call, bool, E> {
    using async_result_type = ff::result_t<bool, E>;
    ff::result_t<GroupJob, E> job;
    explicit Call(ff::result_t<GroupJob, E> input) noexcept : job(transfer::move(input)) {}
    bool available() const noexcept {
        return true;
    }
    void cancel() noexcept {} // The Turn owns physical cancellation. Always join its receipts.
    int submit() noexcept {
        if (job.has_error())
            return -1;
        retain();
        job.value()([this] {
            resume(async_result_type(ff::value_tag, true));
            release();
        });
        return 0;
    }
};
using BP = decltype(ff::make_blueprint<GroupJob, E>() | ff::await<Call>() | ff::end());
using Group = ff::dynamic_when_all_settled<BP>;
struct Join {
    using value_type = Group::async_result_type;
    ff::lite_ptr<std::function<void(bool)>> done;
    void emplace(value_type receipts) noexcept {
        bool ok = receipts.has_value();
        if (ok)
            for (size_t i = 0; i < receipts.value().size(); ++i)
                if (receipts.value()[i].has_error())
                    ok = false;
        (*done)(ok);
    }
};
}
bool run_tool_group(std::vector<GroupJob> jobs, std::function<void(bool)> joined) {
    static const auto parent =
        ff::make_blueprint<ff::dynamic_batch<BP>, E>() | ff::await<Group>() | ff::end();
    static const auto child =
        ff::make_lite_ptr<BP>(ff::make_blueprint<GroupJob, E>() | ff::await<Call>() | ff::end());
    if (!child)
        return false;
    auto port = ff::make_lite_ptr<std::function<void(bool)>>(transfer::move(joined));
    if (!port)
        return false;
    auto runner = ff::make_runner_view(parent, Join{transfer::move(port)});
    return runner(ff::dynamic_batch<BP>{child, transfer::move(jobs), 4});
}
}
