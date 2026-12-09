#pragma once
#include "memory_swap_work.hpp"

namespace pal::native_v1::bootstrap::swap_work {
class GenerationBackground final {
  struct Impl;
  std::unique_ptr<Impl> impl_;

public:
  using Notice = std::function<void(bool)>;
  using AdmissionDone = std::function<void(Receipt, Notice)>;
  using DeliverNotice = std::function<bool(channel::UserRoute, Notice)>;
  using Claim = std::function<Enqueue(ReceiptSink<ControlClaimReceipt>)>;
  using Release = std::function<Enqueue(ControlLease, ReceiptSink<ControlReleaseDisposition>)>;
  using Ready = std::function<bool()>;
  using Closing = std::function<bool()>;
  using Mount = std::function<bool(memory::swap_generation::Result const&)>;
  using Final = std::function<void(std::string, std::optional<memory::swap_generation::Result>, bool, bool, bool)>;
  using Idle = std::function<void()>;
  using Fatal = std::function<void()>;
  GenerationBackground(uv_loop_s&, std::string root, Claim, Release, Ready, Closing, DeliverNotice, Mount, Final, Idle, Fatal);
  ~GenerationBackground();
  GenerationBackground(GenerationBackground const&) = delete;
  GenerationBackground& operator=(GenerationBackground const&) = delete;
  bool valid() const noexcept;
  bool busy() const noexcept;
  bool running(std::string_view) const noexcept;
  Enqueue start(Command, std::string id, AdmissionDone) noexcept;
  Enqueue pause(std::string id, Done) noexcept;
  void stop() noexcept;
};
memory::l3_inventory::Outcome generation_admission_outcome(Receipt);
}
