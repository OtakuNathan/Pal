#pragma once
#include "../persistence/lane.hpp"
#include <Python.h>
namespace portal::pal_live {
class ResidentJournal {
  using Lane = ::pal::native_v1::persistence::Lane;
  using Packed = ::pal::native_v1::persistence::PackedValue;
  using Reply = ::pal::native_v1::persistence::Reply;
  using Code = ::pal::native_v1::persistence::Code;
  using Admission = ::pal::native_v1::persistence::Admission;
  using Taken = ::pal::native_v1::persistence::Taken;
  using Number = ::pal::native_v1::persistence::JournalNumber;
  struct Unlock {
    PyThreadState* state = PyEval_SaveThread();
    ~Unlock() { PyEval_RestoreThread(state); }
  };
  std::unique_ptr<Lane> lane_;

public:
  ResidentJournal(std::string root, Packed key, bool read_only) : ResidentJournal(std::move(root), std::move(key), read_only, false) {}

protected:
  ResidentJournal(std::string root, Packed key, bool read_only, bool async_mode) {
    using namespace ::pal::native_v1::persistence;
    if(key.bytes.size() != 32) {
      OPENSSL_cleanse(key.bytes.data(), key.bytes.size());
      return;
    }
    Hash value{};
    std::copy_n(key.bytes.begin(), value.size(), value.begin());
    OPENSSL_cleanse(key.bytes.data(), key.bytes.size());
    lane_ = std::make_unique<Lane>(std::move(root), Key(value), read_only, async_mode);
    OPENSSL_cleanse(value.data(), value.size());
  }

public:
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
  Reply save_history_metadata(Packed shell, Packed history, ::pal::native_v1::persistence::memory_metadata::WriteQuery metadata, bool rebase) noexcept {
    Unlock unlock;
    return lane_ ? lane_->save_history_metadata(std::move(shell), std::move(history), std::move(metadata), rebase) : Reply{{Code::invalid}};
  }
  int wake_fd() const noexcept { return lane_ ? lane_->wake_fd() : -1; }
  Admission submit_read() noexcept { return lane_ ? lane_->submit_read() : Admission{{Code::invalid}}; }
  Admission submit_save(Packed value, bool rebase) noexcept { return lane_ ? lane_->submit_save(std::move(value), rebase) : Admission{{Code::invalid}}; }
  Admission submit_history(Packed shell, Packed history, bool rebase) noexcept {
    return lane_ ? lane_->submit_history(std::move(shell), std::move(history), rebase) : Admission{{Code::invalid}};
  }
  Admission submit_history_metadata(Packed shell, Packed history, ::pal::native_v1::persistence::memory_metadata::WriteQuery metadata, bool rebase) noexcept {
    return lane_ ? lane_->submit_history_metadata(std::move(shell), std::move(history), std::move(metadata), rebase) : Admission{{Code::invalid}};
  }
  Admission submit_reset(Packed value) noexcept { return lane_ ? lane_->submit_reset(std::move(value)) : Admission{{Code::invalid}}; }
  Taken take(Number ticket) noexcept {
    // The exceptional broken-descriptor path may have to join one exact
    // physical operation. Never hold the interpreter in that cold path.
    Unlock unlock;
    return lane_ ? lane_->take(ticket) : Taken{{Code::invalid}};
  }
  Reply close_async() noexcept { return {lane_ ? lane_->close_async() : ::pal::native_v1::persistence::Failure{Code::invalid}}; }
  Reply save(Packed value, bool rebase) noexcept {
    Unlock unlock;
    return lane_ ? lane_->save(std::move(value), rebase) : Reply{{Code::invalid}};
  }
};
class AsyncResidentJournal : public ResidentJournal {
  using Packed = ::pal::native_v1::persistence::PackedValue;

public:
  AsyncResidentJournal(std::string root, Packed key, bool read_only) : ResidentJournal(std::move(root), std::move(key), read_only, true) {}
};
}
