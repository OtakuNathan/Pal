#pragma once
#include "../execution/file_read_service.hpp"
#include "../execution/file_helper_intents.hpp"

namespace portal::pal_live {
namespace exec = ::pal::native_v1::execution;
namespace read_view = exec::file_read;
namespace logical = exec::logical;
using ReadRequest = read_view::Request;
using ReadReceipt = logical::Receipt<read_view::Result>;
struct FileTicket {
    logical::Code code;
    unsigned id = 0;
    int fd = -1;
};
namespace mutation = exec::file_mutation;
using MutationReceipt = logical::Receipt<mutation::Result>;
template <class Receipt> struct FilePoll {
    std::optional<Receipt> result;
};
using ReadPoll = FilePoll<ReadReceipt>;
struct MutationPoll {
    std::optional<MutationReceipt> result;
    std::optional<mutation::Prepared> prepared{};
};
struct Change {
    std::string scope, path;
    exec::file_commit::Bytes lock_root;
    std::uint64_t bucket;
    std::optional<std::set<std::string, std::less<>>> visible;
    bool edit;
    exec::file_commit::Bytes content;
    std::vector<exec::file_text::Edit> edits;
    bool helper;
    mutation::Request request() && noexcept {
        return {
            {1},
            {{std::move(scope), path, std::string(64, '0')}, std::move(visible)},
            {{path}, 0},
            {edit ? 1u : 0u, path, {}, std::move(content), false, {}, std::move(edits), {}, false},
            {{std::move(path)}, std::move(lock_root), bucket, {}, {}, false, {}, {}, false}};
    }
};

// FF copies the routing capability, never the store or the result. Only
// uv_run on the facet thread can call these ports. No Store loan spans I/O.
class FilePort {
    mutable lease::access::exclusive_access<logical::Store> store_;

  public:
    explicit FilePort(lease::access::exclusive_access<logical::Store> store) noexcept
        : store_(std::move(store)) {}
    auto operator->() noexcept {
        return store_.operator->();
    }
    auto check(ReadRequest const& input) const noexcept {
        return store_.borrow_ro().read(
            [&](auto const& store) { return read_view::preflight(store, input); });
    }
    auto authorize(read_view::Source const& source) const noexcept {
        return store_.borrow_ro().read(
            [&](auto const& store) { return read_view::authorize(store, source); });
    }
    auto publish(read_view::Result const& result) const noexcept {
        return store_.write([&](auto& store) { return read_view::publish(store, result); });
    }
    auto authorize(mutation::Context& value) const noexcept {
        return store_.borrow_ro().read(
            [&](auto const& store) { return mutation::authorize(store, value); });
    }
    auto admit(mutation::Context& value) const noexcept {
        return store_.borrow_ro().read(
            [&](auto const& store) { return mutation::admit(store, value); });
    }
    auto publish(mutation::Context& value) const noexcept {
        return store_.write([&](auto& store) { return mutation::publish(store, value); });
    }
};
template <class Receipt> class FileReply {
    mutable lease::access::exclusive_access<FilePoll<Receipt>> result_;

  public:
    explicit FileReply(lease::access::exclusive_access<FilePoll<Receipt>> result) noexcept
        : result_(std::move(result)) {}
    void send(Receipt value) const noexcept {
        result_.write([&](auto& slot) { slot.result.emplace(std::move(value)); });
    }
    FilePoll<Receipt> take() noexcept {
        return result_.write([](auto& slot) { return std::move(slot); });
    }
};

template <class Receipt> class FileJob {
    uv_loop_t loop_{};
    bool initialized_ = false;
    exec::file_cancellation::Control control_ = exec::file_cancellation::make();
    FilePoll<Receipt> result_;
    FileReply<Receipt> reply_{lease::access::make_rw(result_)};

  public:
    FileJob() = default;
    FileJob(FileJob const&) = delete;
    ~FileJob() {
        if (!initialized_)
            return;
        // Only abrupt interpreter teardown can abandon a submitted request.
        if (uv_loop_alive(&loop_)) {
            control_->cancel();
            uv_run(&loop_, UV_RUN_DEFAULT);
        }
        exec::file_commit::require(uv_loop_close(&loop_) == 0);
    }
    bool helper = false;
    auto control() const noexcept {
        return control_;
    }
    template <class Request>
    FileTicket start(unsigned id, Request input, lease::access::shared_access<FilePort> route,
                     std::optional<logical::Receipt<read_view::Source>> joined = {}) noexcept {
        if (!control_)
            return {logical::Code::allocation_failed};
        if (uv_loop_init(&loop_) != 0)
            return {logical::Code::unavailable};
        initialized_ = true;
        auto authorize = [route](auto& value) {
            return route.read([&](auto const& port) { return port.authorize(value); });
        };
        auto publish = [route](auto& value) {
            return route.read([&](auto const& port) { return port.publish(value); });
        };
        auto sink = [reply = lease::access::make_ro(reply_)](Receipt value) {
            reply.read([&](auto const& port) { port.send(std::move(value)); });
        };
        if constexpr (std::is_same_v<Request, ReadRequest>) {
            auto check = [route](auto const& value) {
                return route.read([&](auto const& port) { return port.check(value); });
            };
            read_view::start(&loop_, std::move(input), check, authorize, publish, sink, control_,
                             std::move(joined));
        } else {
            auto admit = [route](auto& value) {
                return route.read([&](auto const& port) { return port.admit(value); });
            };
            helper = input.helper;
            if (helper)
                mutation::prepare(&loop_, std::move(input).request(), authorize, admit, sink,
                                  control_);
            else
                mutation::start(&loop_, std::move(input).request(), authorize, admit, publish, sink,
                                control_);
        }
        return {logical::Code::ok, id, uv_backend_fd(&loop_)};
    }
    FilePoll<Receipt> drive(bool cancel) noexcept {
        if (cancel)
            control_->cancel();
        if (uv_run(&loop_, UV_RUN_NOWAIT))
            return {};
        auto result = reply_.take();
        if (!result.result)
            result.result.emplace(Receipt{logical::Code::indeterminate});
        return result;
    }
};
}
