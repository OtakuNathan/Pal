#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
            {{std::exchange(scope, {}), path, std::string(64, '0')}, std::exchange(visible, {})},
            {{path}, 0},
            {edit ? 1u : 0u,
             path,
             {},
             std::exchange(content, {}),
             false,
             {},
             std::exchange(edits, {}),
             {},
             false},
            {{std::exchange(path, {})},
             std::exchange(lock_root, {}),
             bucket,
             {},
             {},
             false,
             {},
             {},
             false}};
    }
};

// FF copies the routing capability, never the store or the result. Only
// uv_run on the facet thread can call these ports. No Store loan spans I/O.
class FileStore final : public logical::Store {
  public:
    auto check(ReadRequest const* request) const noexcept {
        return read_view::preflight(this, request);
    }
    auto authorize(read_view::Source const* source) const noexcept {
        return read_view::authorize(this, source);
    }
    auto publish(read_view::Result const* result) noexcept {
        return read_view::publish(this, result);
    }
    auto authorize(mutation::Context* value) const noexcept {
        return mutation::authorize(this, value);
    }
    auto admit(mutation::Context* value) const noexcept {
        return mutation::admit(this, value);
    }
    auto publish(mutation::Context* value) noexcept {
        return mutation::publish(this, value);
    }
};
class FilePort {
    friend class FileAuthority;
    mutable lease::access::exclusive_access<FileStore> store_;

  public:
    explicit FilePort(lease::access::exclusive_access<FileStore> store) noexcept
        : store_(::pal::native_v1::transfer::move(store)) {}
    auto check(ReadRequest const* input) const noexcept {
        return store_.borrow_ro()->check(input);
    }
    template <class T> auto authorize(T* input) const noexcept {
        return store_.borrow_ro()->authorize(input);
    }
    template <class T> auto publish(T* output) const noexcept {
        return store_->publish(output);
    }
    auto admit(mutation::Context* input) const noexcept {
        return store_.borrow_ro()->admit(input);
    }
};
template <class Receipt> class FileReply {
    mutable lease::access::exclusive_access<FilePoll<Receipt>> result_;

  public:
    explicit FileReply(lease::access::exclusive_access<FilePoll<Receipt>> result) noexcept
        : result_(::pal::native_v1::transfer::move(result)) {}
    void send(Receipt value) const noexcept {
        result_->result.emplace(::pal::native_v1::transfer::move(value));
    }
    FilePoll<Receipt> take() noexcept {
        return {std::exchange(result_->result, std::nullopt)};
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
        auto authorize = [route](auto* value) { return route->authorize(value); };
        auto publish = [route](auto* value) { return route->publish(value); };
        auto sink = [reply = lease::access::make_ro(reply_)](Receipt value) {
            reply->send(::pal::native_v1::transfer::move(value));
        };
        if constexpr (std::is_same_v<Request, ReadRequest>) {
            auto check = [route](auto* value) { return route->check(value); };
            read_view::start(&loop_, ::pal::native_v1::transfer::move(input), check, authorize,
                             publish, sink, control_, ::pal::native_v1::transfer::move(joined));
        } else {
            auto admit = [route](auto* value) { return route->admit(value); };
            helper = input.helper;
            if (helper)
                mutation::prepare(&loop_, ::pal::native_v1::transfer::move(input).request(),
                                  authorize, admit, sink, control_);
            else
                mutation::start(&loop_, ::pal::native_v1::transfer::move(input).request(),
                                authorize, admit, publish, sink, control_);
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
