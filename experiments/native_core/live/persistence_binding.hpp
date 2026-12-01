#pragma once
#include "../persistence/lane.hpp"
#include <Python.h>
namespace portal::pal_live {
class ResidentJournal {
  using Lane = ::pal::native_v1::persistence::Lane;
  using Packed = ::pal::native_v1::persistence::PackedValue;
  using Reply = ::pal::native_v1::persistence::Reply;
  using Code = ::pal::native_v1::persistence::Code;
  struct Unlock {
    PyThreadState* state = PyEval_SaveThread();
    ~Unlock() { PyEval_RestoreThread(state); }
  };
  std::unique_ptr<Lane> lane_;

public:
  ResidentJournal(std::string root, Packed key, bool read_only) {
    using namespace ::pal::native_v1::persistence;
    if(key.bytes.size() != 32) {
      OPENSSL_cleanse(key.bytes.data(), key.bytes.size());
      return;
    }
    Hash value{};
    std::copy_n(key.bytes.begin(), value.size(), value.begin());
    OPENSSL_cleanse(key.bytes.data(), key.bytes.size());
    lane_ = std::make_unique<Lane>(std::move(root), Key(value), read_only);
    OPENSSL_cleanse(value.data(), value.size());
  }
  Reply status() const noexcept { return {lane_ ? lane_->status() : ::pal::native_v1::persistence::Failure{Code::invalid}}; }
  Reply read() noexcept {
    Unlock unlock;
    return lane_ ? lane_->read() : Reply{{Code::invalid}};
  }
  Reply reset(Packed value) noexcept {
    Unlock unlock;
    return lane_ ? lane_->reset(std::move(value)) : Reply{{Code::invalid}};
  }
  Reply save_history(Packed shell, Packed history, bool rebase) noexcept {
    Unlock unlock;
    return lane_ ? lane_->save_history(std::move(shell), std::move(history), rebase) : Reply{{Code::invalid}};
  }
  Reply save(Packed value, bool rebase) noexcept {
    Unlock unlock;
    return lane_ ? lane_->save(std::move(value), rebase) : Reply{{Code::invalid}};
  }
};
}
