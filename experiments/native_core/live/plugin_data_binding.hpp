#pragma once
#include "../config/plugin_data_lane.hpp"
#include "../config/plugin_dependency.hpp"
#include "../config/plugin_registration.hpp"
#include <Python.h>

namespace portal::pal_live {
class PluginRegistration {
  using Value = ::pal::native_v1::config::plugin_registration::Owner;
  using Receipt = ::pal::native_v1::config::plugin_registration::Receipt;
  Value owner_;
  bool compatible_;
  Receipt refused() const noexcept { return {::pal::native_v1::config::plugin_registration::Code::unavailable, owner_.observe().phase, false}; }

public:
  explicit PluginRegistration(unsigned version) noexcept : compatible_(version == 1) {}
  Receipt observe() const noexcept { return compatible_ ? owner_.observe() : refused(); }
  Receipt advance(::pal::native_v1::config::plugin_registration::Advance value) noexcept { return compatible_ ? owner_.advance(value) : refused(); }
  Receipt retire(bool owns) noexcept { return compatible_ ? owner_.retire(owns) : refused(); }
};
class PluginData {
  using Lane = ::pal::native_v1::config::plugin_data::Lane;
  struct Unlock {
    PyThreadState* state = PyEval_SaveThread();
    ~Unlock() { PyEval_RestoreThread(state); }
  };
  std::unique_ptr<Lane> lane_;

public:
  explicit PluginData(std::string path) {
    Unlock unlock;
    lane_ = std::make_unique<Lane>(std::move(path));
  }
  ::pal::native_v1::config::plugin_dependency::Reply graph(::pal::native_v1::config::plugin_dependency::Query value) const {
    Unlock unlock;
    return ::pal::native_v1::config::plugin_dependency::plan(std::move(value));
  }
  ~PluginData() {
    Unlock unlock;
    lane_.reset();
  }
  ::pal::native_v1::config::plugin_data::Status status() const { return lane_->status(); }
  ::pal::native_v1::config::plugin_data::Reply apply(::pal::native_v1::config::plugin_data::Command value) {
    Unlock unlock;
    return lane_->apply(std::move(value));
  }
};
}
