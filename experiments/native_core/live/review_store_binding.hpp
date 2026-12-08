#pragma once
#include "../history/review_store_lane.hpp"
#include <Python.h>

namespace portal::pal_live {
class MemoryReviewStore {
  using Lane = ::pal::native_v1::memory::review::Lane;
  struct Unlock {
    PyThreadState* state = PyEval_SaveThread();
    ~Unlock() { PyEval_RestoreThread(state); }
  };
  std::unique_ptr<Lane> lane_;

public:
  explicit MemoryReviewStore(::pal::native_v1::memory::review::Open input) {
    Unlock unlock;
    lane_ = std::make_unique<Lane>(std::move(input));
  }
  ~MemoryReviewStore() {
    Unlock unlock;
    lane_.reset();
  }
  ::pal::native_v1::memory::review::Status status() const { return lane_->status(); }
  ::pal::native_v1::memory::review::Reply apply(::pal::native_v1::memory::review::Command value) {
    Unlock unlock;
    return lane_->apply(std::move(value));
  }
};
}
