#pragma once
#include "../execution/file_read_service.hpp"

namespace portal::pal_live {
namespace exec = ::pal::native_v1::execution;
namespace read_view = exec::file_read;
namespace logical = exec::logical;
using ReadRequest = read_view::Request;
using ReadReceipt = logical::Receipt<read_view::Result>;
struct ReadTicket {
  logical::Code code;
  unsigned id = 0;
  int fd = -1;
};
struct ReadPoll {
  std::optional<ReadReceipt> result;
};

// FF copies the routing capability, never the store or the result. Only
// uv_run on the facet thread can call these ports. No Store loan spans I/O.
class ReadPort {
  mutable lease::access::exclusive_access<logical::Store> store_;

public:
  explicit ReadPort(lease::access::exclusive_access<logical::Store> store) noexcept : store_(std::move(store)) {}
  auto operator->() noexcept { return store_.operator->(); }
  auto check(ReadRequest const& input) const noexcept {
    return store_.borrow_ro().read([&](auto const& store) { return read_view::preflight(store, input); });
  }
  auto authorize(read_view::Source const& source) const noexcept {
    return store_.borrow_ro().read([&](auto const& store) { return read_view::authorize(store, source); });
  }
  auto publish(read_view::Result const& result) const noexcept {
    return store_.write([&](auto& store) { return read_view::publish(store, result); });
  }
};
class ReadReply {
  mutable lease::access::exclusive_access<ReadPoll> result_;

public:
  explicit ReadReply(lease::access::exclusive_access<ReadPoll> result) noexcept : result_(std::move(result)) {}
  void send(ReadReceipt value) const noexcept {
    result_.write([&](auto& slot) { slot.result.emplace(std::move(value)); });
  }
  ReadPoll take() noexcept {
    return result_.write([](auto& slot) { return std::move(slot); });
  }
};

class ReadJob {
  uv_loop_t loop_{};
  bool initialized_ = false;
  exec::file_cancellation::Control control_ = exec::file_cancellation::make();
  ReadPoll result_;
  ReadReply reply_{lease::access::make_rw(result_)};

public:
  ReadJob() = default;
  ReadJob(ReadJob const&) = delete;
  ~ReadJob() {
    if(!initialized_) return;
    // Only abrupt interpreter teardown can abandon a submitted request.
    if(uv_loop_alive(&loop_)) {
      control_->cancel();
      uv_run(&loop_, UV_RUN_DEFAULT);
    }
    exec::file_commit::require(uv_loop_close(&loop_) == 0);
  }
  ReadTicket start(unsigned id, ReadRequest input, lease::access::shared_access<ReadPort> route) noexcept {
    if(!control_) return {logical::Code::allocation_failed};
    if(uv_loop_init(&loop_) != 0) return {logical::Code::unavailable};
    initialized_ = true;
    read_view::start(
        &loop_, std::move(input), [route](auto const& input) { return route.read([&](auto const& port) { return port.check(input); }); },
        [route](auto const& source) { return route.read([&](auto const& port) { return port.authorize(source); }); },
        [route](auto const& result) { return route.read([&](auto const& port) { return port.publish(result); }); },
        [reply = lease::access::make_ro(reply_)](ReadReceipt value) { reply.read([&](auto const& port) { port.send(std::move(value)); }); }, control_);
    return {logical::Code::ok, id, uv_backend_fd(&loop_)};
  }
  ReadPoll drive(bool cancel) noexcept {
    if(cancel) control_->cancel();
    if(uv_run(&loop_, UV_RUN_NOWAIT)) return {};
    auto result = reply_.take();
    if(!result.result) result.result.emplace(ReadReceipt{logical::Code::indeterminate});
    return result;
  }
};
}
