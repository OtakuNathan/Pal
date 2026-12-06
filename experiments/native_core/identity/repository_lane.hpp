#pragma once
#include "repository.hpp"
#include "../execution/owner_cell.hpp"
#include "../detail/blocking_replies.hpp"
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <cstdio>
#include <semaphore>

namespace pal::native_v1::identity {
class RepositoryLane {
  using Cell = execution::OwnerCell<Repository>;
  using Executor = flux_foundry::uv_executor;
  using Task = flux_foundry::task_wrapper_sbo;
  std::optional<std::string> path_;
  ::pal::native_v1::detail::BlockingReplies<16, 1024> replies_{16};
  uv_loop_t loop_{};
  uv_thread_t thread_{};
  std::binary_semaphore ready_{0};
  std::optional<Executor> executor_;
  std::unique_ptr<Cell> owner_;
  StorageReply init_{StorageCode::unavailable};
  bool started_ = false;
  static void entry(void* raw) noexcept { static_cast<RepositoryLane*>(raw)->run(); }
  void run() noexcept {
    owner_ = std::make_unique<Cell>();
    init_ = owner_->write([path = std::move(*path_)](Repository& owner) mutable { return owner.configure(std::move(path)); });
    path_.reset();
    if(!init_) {
      owner_.reset();
      ready_.release();
      return;
    }
    if(auto error = uv_loop_init(&loop_); error != 0) {
      init_ = {StorageCode::unavailable, error};
      owner_.reset();
      ready_.release();
      return;
    }
    executor_.emplace(std::nothrow, &loop_, 32, 16);
    if(executor_->error() != 0) {
      init_ = {StorageCode::unavailable, executor_->error()};
      executor_.reset();
      owner_.reset();
      (void)uv_loop_close(&loop_);
      ready_.release();
      return;
    }
    ready_.release();
    (void)uv_run(&loop_, UV_RUN_DEFAULT);
    owner_.reset();
    if(uv_loop_close(&loop_) != 0) std::fputs("native identity FF loop close failed\n", stderr);
  }

public:
  explicit RepositoryLane(std::string path) : path_(std::move(path)) {
    if(!replies_) {
      init_ = {StorageCode::unavailable, UV_ENOMEM};
      return;
    }
    if(auto error = uv_thread_create(&thread_, entry, this); error != 0) {
      init_ = {StorageCode::unavailable, error};
      return;
    }
    started_ = true;
    ready_.acquire();
  }
  RepositoryLane(RepositoryLane const&) = delete;
  RepositoryLane& operator=(RepositoryLane const&) = delete;
  ~RepositoryLane() {
    if(started_) {
      if(executor_) executor_->close();
      if(uv_thread_join(&thread_) != 0) std::terminate();
    }
  }
  [[nodiscard]] StorageReply status() const { return init_; }
  [[nodiscard]] StorageReply apply(StorageCommand value) noexcept {
    if(!init_) return init_;
    auto ticket = replies_.try_reserve();
    if(!ticket) return {StorageCode::busy};
    Task task{[this, ticket = *ticket, value = std::move(value)]() mutable noexcept {
      replies_.complete(ticket, owner_->write([value = std::move(value)](Repository& owner) mutable { return owner.apply(std::move(value)); }));
    }};
    if(executor_->try_dispatch_batch(&task, 1) != 1) {
      replies_.refuse(*ticket);
      return {StorageCode::busy};
    }
    return replies_.take<StorageReply>(*ticket);
  }
};
}
