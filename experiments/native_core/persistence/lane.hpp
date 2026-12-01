#pragma once
#include "journal.hpp"
#include "../execution/owner_cell.hpp"
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <semaphore>

namespace pal::native_v1::persistence {
// Dedicated FF storage lane: disk fsync and mmap replay cannot stall the
// resident or execution owner. All journal values and the scoped Lease
// authority live on this single consumer. Producer holds only a receipt.
class Lane {
  using Cell = execution::OwnerCell<Journal>;
  using Executor = flux_foundry::uv_executor;
  using Task = flux_foundry::task_wrapper_sbo;
  struct Start {
    std::string root;
    Key key;
    bool read_only;
  };
  std::optional<Start> start_;
  uv_loop_t loop_{};
  uv_thread_t thread_{};
  std::binary_semaphore ready_{0};
  std::optional<Executor> executor_;
  std::unique_ptr<Cell> cell_;
  Failure init_{Code::unavailable};
  bool started_ = false;
  static void entry(void* raw) noexcept { static_cast<Lane*>(raw)->run(); }
  void run() noexcept {
    if(auto error = uv_loop_init(&loop_); error != 0) {
      init_.system = error;
      ready_.release();
      return;
    }
    executor_.emplace(std::nothrow, &loop_, 32, 16);
    if(executor_->error() != 0) {
      init_.system = executor_->error();
      executor_.reset();
      (void)uv_loop_close(&loop_);
      ready_.release();
      return;
    }
    cell_ = std::make_unique<Cell>(std::move(start_->root), std::move(start_->key), start_->read_only);
    start_.reset();
    init_ = {};
    ready_.release();
    (void)uv_run(&loop_, UV_RUN_DEFAULT);
    cell_->write([](Journal& journal) { journal.close(); });
    cell_.reset();
    if(uv_loop_close(&loop_) != 0) std::fputs("native journal FF loop close failed\n", stderr);
  }
  template <class F> Reply dispatch(F fn) noexcept {
    if(!init_.ok()) return {init_};
    struct Receipt {
      std::binary_semaphore done{0};
      Reply reply;
    };
    // Both parties retain this one completion receipt until semaphore
    // release returns. There is no shared journal or escaping Lease.
    auto receipt = std::make_shared<Receipt>();
    Task task{[this, receipt, fn = std::move(fn)]() mutable noexcept {
      receipt->reply = cell_->write(std::move(fn));
      receipt->done.release();
    }};
    if(executor_->try_dispatch_batch(&task, 1) != 1) return {{Code::busy}};
    receipt->done.acquire();
    return std::move(receipt->reply);
  }

public:
  Lane(std::string root, Key key, bool read_only) : start_(Start{std::move(root), std::move(key), read_only}) {
    if(auto error = uv_thread_create(&thread_, entry, this); error != 0) {
      init_.system = error;
      return;
    }
    started_ = true;
    ready_.acquire();
  }
  Lane(Lane const&) = delete;
  Lane& operator=(Lane const&) = delete;
  ~Lane() {
    // Destruction is after the binding's last active call. FF drains
    // admitted work, then the native owner destroys its key and state.
    if(started_) {
      if(executor_) executor_->close();
      if(uv_thread_join(&thread_) != 0) std::terminate();
    }
  }
  [[nodiscard]] Reply read() noexcept {
    return dispatch([](Journal& journal) { return journal.read(); });
  }
  [[nodiscard]] Reply save(PackedValue value, bool rebase) noexcept {
    return dispatch([value = std::move(value), rebase](Journal& journal) mutable { return journal.save(std::move(value), rebase); });
  }
  [[nodiscard]] Reply save_history(PackedValue shell, PackedValue history, bool rebase) noexcept {
    return dispatch([shell = std::move(shell), history = std::move(history), rebase](Journal& journal) mutable {
      return journal.save_history(std::move(shell), std::move(history), rebase);
    });
  }
  [[nodiscard]] Reply reset(PackedValue value) noexcept {
    return dispatch([value = std::move(value)](Journal& journal) mutable { return journal.reset(std::move(value)); });
  }
  [[nodiscard]] Failure status() const noexcept { return init_; }
};
}
