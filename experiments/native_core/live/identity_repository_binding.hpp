#pragma once
#include "../identity/repository_lane.hpp"
#include <Python.h>
namespace portal::pal_live {
class IdentityRepository {
  using Lane = ::pal::native_v1::identity::RepositoryLane;
  using Reply = ::pal::native_v1::identity::StorageReply;
  using Command = ::pal::native_v1::identity::StorageCommand;
  struct Unlock {
    PyThreadState* state = PyEval_SaveThread();
    ~Unlock() { PyEval_RestoreThread(state); }
  };
  std::unique_ptr<Lane> lane_;

public:
  explicit IdentityRepository(std::string path) {
    Unlock unlock;
    lane_ = std::make_unique<Lane>(std::move(path));
  }
  ~IdentityRepository() {
    Unlock unlock;
    lane_.reset();
  }
  Reply status() const { return lane_->status(); }
  Reply apply(Command command) noexcept {
    Unlock unlock;
    return lane_->apply(std::move(command));
  }
};
}
